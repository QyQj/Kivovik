#Requires -RunAsAdministrator
param([Parameter(Mandatory)][ValidateSet('Prepare','Resume','Remove','Keep','Driver')][string]$Action, [string]$Source)
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
$homeDir = Join-Path ([Environment]::GetFolderPath('ProgramFiles')) 'Kivovik.Startup'
$bootKey = 'HKLM:\SOFTWARE\KivovikService'
function Assert-Directory([string]$Path) {
    $item = Get-Item -LiteralPath $Path -Force
    if (!$item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw "Unsafe directory: $Path"
    }
}
function Initialize-InstallDirectory {
    if (!(Test-Path -LiteralPath $homeDir)) {
        $acl = New-Object Security.AccessControl.DirectorySecurity
        $acl.SetSecurityDescriptorSddlForm('O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FRFX;;;BU)(A;OICI;FRFX;;;SU)')
        [void][IO.Directory]::CreateDirectory($homeDir, $acl)
    }
    Assert-Directory $homeDir
    if (![Environment]::Is64BitProcess) { throw 'Use 64-bit Windows PowerShell.' }
    $acl = Get-Acl -LiteralPath $homeDir
    $owners = 'S-1-5-18','S-1-5-32-544'
    if (!$acl.AreAccessRulesProtected -or $acl.GetOwner([Security.Principal.SecurityIdentifier]).Value -notin $owners) {
        throw "Unexpected owner or inherited permissions: $homeDir"
    }
    foreach ($rule in $acl.GetAccessRules($true,$true,[Security.Principal.SecurityIdentifier])) {
        if ($rule.AccessControlType -ne 'Allow' -or
            ($rule.IdentityReference.Value -notin $owners -and ([int]$rule.FileSystemRights -band (-bnot 0x1200a9)))) {
            throw "Unexpected write permission: $homeDir"
        }
    }
}
function Get-ManagedServices {
    foreach ($name in 'KivovikService','KivovikWorker') {
        $service = Get-CimInstance Win32_Service -Filter "Name='$name'"
        if (!$service) { continue }
        $account = if ($name -eq 'KivovikService') { 'NT SERVICE\KivovikService' } else { 'LocalSystem' }
        if ($service.StartName -ne $account -or $service.PathName -ne ('"{0}\{1}.exe"' -f $homeDir,$name)) {
            throw "Service belongs to a different installation: $name"
        }
        $service
    }
}
function Get-LogonFolder {
    $scheduler = New-Object -ComObject Schedule.Service
    $scheduler.Connect()
    $folder = $scheduler.GetFolder('\')
    foreach ($task in $folder.GetTasks(1)) {
        if ($task.Name -ne 'Kivovik - Desktop') { continue }
        $actions = $task.Definition.Actions
        if ($actions.Count -ne 1 -or $actions.Item(1).Path -ne "$homeDir\Kivovik.exe" -or
            $actions.Item(1).Arguments -ne '--after-sign-in') {
            throw 'Unexpected Kivovik - Desktop task.'
        }
        return $folder
    }
}
function Stop-HostProcesses($Services) {
    if (Get-Process -Name Kivovik -ErrorAction SilentlyContinue) {
        throw '请先从托盘退出 Kivovik，再重试。'
    }
    foreach ($service in $Services) {
        $controller = Get-Service -Name $service.Name
        try {
            if ($controller.Status -ne 'Stopped') {
                $controller.Stop()
                $controller.WaitForStatus('Stopped',[TimeSpan]::FromSeconds(30))
            }
        } finally { $controller.Dispose() }
    }
    $until = [DateTime]::UtcNow.AddSeconds(15)
    while (Get-Process -Name KivovikStream,KivovikDisplay,KivovikWorker,KivovikService -ErrorAction SilentlyContinue) {
        if ([DateTime]::UtcNow -gt $until) { throw 'Kivovik host processes are still running.' }
        Start-Sleep -Milliseconds 250
    }
}
function Remove-EmptyDirectory([string]$Path) {
    if (!(Get-ChildItem -LiteralPath $Path -Force)) { [IO.Directory]::Delete($Path) }
}
function Remove-ClientData {
    $ini = "$homeDir\Kivovik.ini"
    if (Test-Path -LiteralPath $ini -PathType Leaf) { Remove-Item -LiteralPath $ini -Force }
    Remove-Logs "$homeDir\logs"
    foreach ($name in 'Kivovik','EjyRDP') {
        $folder = Join-Path ([Environment]::GetFolderPath('ApplicationData')) $name
        if (!(Test-Path -LiteralPath $folder)) { continue }
        Assert-Directory $folder
        $profileFile = Join-Path $folder 'default.ini'
        if (Test-Path -LiteralPath $profileFile -PathType Leaf) { Remove-Item -LiteralPath $profileFile -Force }
        Remove-EmptyDirectory $folder
    }
    $root = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'Kivovik'
    foreach ($folder in $root,"$root\Kivovik","$root\Kivovik\cache") {
        if (!(Test-Path -LiteralPath $folder)) { break }
        Assert-Directory $folder
    }
    $cache = "$root\Kivovik\cache"
    if (Test-Path -LiteralPath $cache) {
        foreach ($file in Get-ChildItem -LiteralPath $cache -Force -File) {
            if ($file.Name -match '^(video-encoders\.cache|qtpipelinecache-[\w-]+)$') {
                Remove-Item -LiteralPath $file.FullName -Force
            }
        }
    }
    foreach ($folder in $cache,"$root\Kivovik",$root) {
        if (Test-Path -LiteralPath $folder) { Remove-EmptyDirectory $folder }
    }
}
function Remove-Logs([string]$Path) {
    if (!(Test-Path -LiteralPath $Path)) { return }
    Assert-Directory $Path
    foreach ($file in Get-ChildItem -LiteralPath $Path -File -Force) {
        if ($file.Name -match '^(host|controller)(-udp)?\.jsonl(\.\d+)?$') {
            Remove-Item -LiteralPath $file.FullName -Force
        }
    }
    if (!(Get-ChildItem -LiteralPath $Path -Force)) { [IO.Directory]::Delete($Path) }
}
function Remove-ServiceProfile {
    # The SID belongs to NT SERVICE\KivovikService, independent of the computer or installing user.
    $cleanup = {
        $ErrorActionPreference = 'Stop'
        if (Test-Path 'HKLM:\SYSTEM\CurrentControlSet\Services\KivovikService') { return }
        $sid = 'S-1-5-80-2922959637-850084045-629905443-3036187474-2616848127'
        $entry = Get-CimInstance Win32_UserProfile -Filter "SID='$sid'"
        if (!$entry) { return }
        if ($entry.Special -or $entry.LocalPath -ne "$env:SystemRoot\ServiceProfiles\KivovikService") {
            throw 'Unexpected service profile.'
        }
        if ($entry.Loaded) { return $true }
        $entry | Remove-CimInstance
    }
    if (!(& $cleanup)) { return }
    # SCM can keep the virtual account hive open until restart. Never forcibly unload a live hive.
    $taskName = 'Kivovik - Remove service profile'
    $command = @"
if (!(& { $cleanup })) {
    Unregister-ScheduledTask -TaskName '$taskName' -TaskPath '\' -Confirm:`$false
}
"@
    $encoded = [Convert]::ToBase64String([Text.Encoding]::Unicode.GetBytes($command))
    $job = New-ScheduledTaskAction -Execute "$PSHOME\powershell.exe" -Argument "-NoProfile -NonInteractive -EncodedCommand $encoded"
    $existing = Get-ScheduledTask -TaskPath '\' -TaskName $taskName -ErrorAction SilentlyContinue
    if ($existing -and $existing.Actions.Count -eq 1 -and
        $existing.Actions[0].Execute -eq $job.Execute -and $existing.Actions[0].Arguments -ceq $job.Arguments) {
        exit 3010
    }
    $settings = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries
    Register-ScheduledTask -TaskName $taskName -TaskPath '\' -Action $job -Trigger (New-ScheduledTaskTrigger -AtStartup) `
        -Settings $settings -User 'SYSTEM' -RunLevel Highest -ErrorAction Stop | Out-Null
    exit 3010
}
function Remove-Host($Services,$Folder) {
    if ($Folder) { $Folder.DeleteTask('Kivovik - Desktop',0) }
    foreach ($service in $Services) {
        & "$env:SystemRoot\System32\sc.exe" delete $service.Name
        if ($LASTEXITCODE) { throw "Cannot remove $($service.Name) ($LASTEXITCODE)" }
    }
    foreach ($service in $Services) {
        $until = [DateTime]::UtcNow.AddSeconds(10)
        while (Test-Path "HKLM:\SYSTEM\CurrentControlSet\Services\$($service.Name)") {
            if ([DateTime]::UtcNow -gt $until) { throw '请关闭服务管理器并重试卸载。' }
            Start-Sleep -Milliseconds 250
        }
    }
    if (Test-Path -LiteralPath $bootKey) {
        Remove-Item -LiteralPath $bootKey -Recurse -Force
    }
}
try {
    Initialize-InstallDirectory
    if ($Action -eq 'Driver') {
        . "$PSScriptRoot\VirtualDisplay.ps1"
        Install-DisplayDriver $Source
        exit 0
    }
    $services = @(Get-ManagedServices)
    if ($Action -eq 'Resume') {
        if ($services | Where-Object { $_.Name -eq 'KivovikService' -and $_.StartMode -eq 'Auto' }) {
            Start-Service KivovikService
        }
        exit 0
    }
    $folder = Get-LogonFolder
    if ($Action -eq 'Prepare' -and ($services | Where-Object {
        $_.Name -eq 'KivovikService' -and $_.State -eq 'Running'
    })) { Write-Output 'HostRunning' }
    Stop-HostProcesses $services
    if ($Action -in 'Remove','Keep') {
        . "$PSScriptRoot\VirtualDisplay.ps1"
        Remove-DisplayDriver
        Remove-Host $services $folder
        if ($Action -eq 'Remove') { Remove-ClientData }
        $local = "$env:SystemRoot\ServiceProfiles\KivovikService\AppData\Local"
        foreach ($name in 'KivovikService','KivovikStream') {
            $data = Join-Path $local $name
            if (Test-Path -LiteralPath $data) {
                Assert-Directory $data
                Remove-Logs "$data\logs"
                Remove-EmptyDirectory $data
            }
        }
        Remove-ServiceProfile
    }
} catch {
    [Console]::Error.WriteLine($_.Exception.Message)
    exit 1
}
