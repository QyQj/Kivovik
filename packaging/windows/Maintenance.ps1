#Requires -RunAsAdministrator
param(
    [Parameter(Mandatory)][ValidateSet('Prepare','Resume','Remove','Keep','Driver','Migrate')][string]$Action,
    [Parameter(Mandatory)][string]$InstallDir,
    [string]$Previous,
    [string]$Source,
    [version]$PackageVersion,
    [switch]$UpgradeDriver,
    [switch]$UsePrivatePath,
    [switch]$KeepDriver
)
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
$homeDir = [IO.Path]::GetFullPath($InstallDir).TrimEnd('\')
$legacyDir = if ($Previous) { [IO.Path]::GetFullPath($Previous).TrimEnd('\') } else { "$env:ProgramFiles\Kivovik.Startup" }
$upgrade = $Action -in 'Prepare','Migrate','Resume' -and $legacyDir -ne $homeDir -and
    (Test-Path -LiteralPath "$legacyDir\Kivovik.exe")
$bootKey = 'HKLM:\SOFTWARE\KivovikService'
function Assert-Directory([string]$Path) {
    $item = Get-Item -LiteralPath $Path -Force
    if (!$item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw "Unsafe directory: $Path"
    }
}
function Assert-InstallPath {
    if ($homeDir -notmatch '^[a-z]:\\.+' -or $homeDir -match '[\[\]"]' -or
        [IO.DriveInfo]::new($homeDir.Substring(0,3)).DriveType -ne 'Fixed') {
        throw '请选择本地固定磁盘上的独立安装目录。'
    }
    $data = Join-Path ([Environment]::GetFolderPath('CommonApplicationData')) 'Kivovik'
    foreach ($other in @($data) + @(if ($upgrade) { $legacyDir })) {
        if ($homeDir -eq $other -or $homeDir.StartsWith("$other\",'OrdinalIgnoreCase') -or
            $other.StartsWith("$homeDir\",'OrdinalIgnoreCase')) { throw '安装目录不能与数据目录或旧版目录重叠。' }
    }
    $trusted = 'S-1-5-18','S-1-5-32-544','S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464'
    for ($parent = [IO.Directory]::GetParent($homeDir); $parent; $parent = $parent.Parent) {
        if (!$parent.Exists) { continue }
        Assert-Directory $parent.FullName
        $acl = Get-Acl -LiteralPath $parent.FullName
        if ($parent.Parent -and $acl.GetOwner([Security.Principal.SecurityIdentifier]).Value -notin $trusted) {
            throw "请选择由管理员管理的上级目录。$parent"
        }
        foreach ($rule in $acl.GetAccessRules($true,$true,[Security.Principal.SecurityIdentifier])) {
            if ($rule.AccessControlType -ne 'Allow' -or ($rule.PropagationFlags -band 2)) { continue }
            if ($rule.IdentityReference.Value -in $trusted) { continue }
            # A writable parent must not allow another user to replace the service directory.
            $mask = if ($parent.Parent) { 0xD0040 } else { 0x40 }
            if ([int]$rule.FileSystemRights -band $mask) { throw "上级目录允许非管理员替换服务目录，请选择其他位置。$parent" }
        }
    }
    if (!(Test-Path -LiteralPath $homeDir)) { return }
    Assert-Directory $homeDir
    if (Test-Path -LiteralPath "$homeDir\Kivovik.exe" -PathType Leaf) {
        if ((Get-Item -LiteralPath "$homeDir\Kivovik.exe").VersionInfo.ProductName -eq 'Kivovik') { return }
    }
    $unexpected = Get-ChildItem -LiteralPath $homeDir -Force |
        Where-Object Name -NotIn 'VirtualDisplay','Kivovik.ini','logs' | Select-Object -First 1
    if ($unexpected) { throw '所选目录包含其他文件，请选择空目录或原 Kivovik 安装目录。' }
}
function Initialize-InstallDirectory([string]$Path) {
    if (Test-Path -LiteralPath $Path) {
        Assert-Directory $Path
        if ($Path -eq $homeDir -and $Action -eq 'Prepare' -and
            !(Get-ChildItem -LiteralPath $Path -Force | Where-Object Name -ne 'VirtualDisplay')) {
            # 0.6.0 used this parent only for its virtual display configuration.
            if (Test-Path "$Path\VirtualDisplay") { Assert-Directory "$Path\VirtualDisplay" }
            $acl = Get-Acl -LiteralPath $Path
            if ($acl.GetOwner([Security.Principal.SecurityIdentifier]).Value -notin 'S-1-5-18','S-1-5-32-544') {
                throw "Unexpected owner: $Path"
            }
            $acl.SetSecurityDescriptorSddlForm('D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FRFX;;;BU)(A;OICI;FRFX;;;SU)',
                [Security.AccessControl.AccessControlSections]::Access)
            Set-Acl -LiteralPath $Path -AclObject $acl
        }
    } else {
        $acl = New-Object Security.AccessControl.DirectorySecurity
        $acl.SetSecurityDescriptorSddlForm('O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FRFX;;;BU)(A;OICI;FRFX;;;SU)')
        [void][IO.Directory]::CreateDirectory($Path, $acl)
    }
    Assert-Directory $Path
    if (![Environment]::Is64BitProcess) { throw 'Use 64-bit Windows PowerShell.' }
    $acl = Get-Acl -LiteralPath $Path
    $owners = 'S-1-5-18','S-1-5-32-544'
    if (!$acl.AreAccessRulesProtected -or $acl.GetOwner([Security.Principal.SecurityIdentifier]).Value -notin $owners) {
        throw "Unexpected owner or inherited permissions: $Path"
    }
    foreach ($rule in $acl.GetAccessRules($true,$true,[Security.Principal.SecurityIdentifier])) {
        if ($rule.AccessControlType -ne 'Allow' -or
            ($rule.IdentityReference.Value -notin $owners -and ([int]$rule.FileSystemRights -band (-bnot 0x1200a9)))) {
            throw "Unexpected write permission: $Path"
        }
    }
}
function Get-ManagedServices {
    foreach ($name in 'KivovikService','KivovikWorker') {
        $service = Get-CimInstance Win32_Service -Filter "Name='$name'"
        if (!$service) { continue }
        $account = if ($name -eq 'KivovikService') { 'NT SERVICE\KivovikService' } else { 'LocalSystem' }
        $paths = @('"{0}\{1}.exe"' -f $homeDir,$name)
        if ($upgrade) { $paths += '"{0}\{1}.exe"' -f $legacyDir,$name }
        if ($service.StartName -ne $account -or $service.PathName -notin $paths) {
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
        $paths = @("$homeDir\Kivovik.exe")
        if ($upgrade) { $paths += "$legacyDir\Kivovik.exe" }
        if ($actions.Count -ne 1 -or $actions.Item(1).Path -notin $paths -or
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
    if ($Action -eq 'Prepare') { Assert-InstallPath }
    if ($upgrade) { Initialize-InstallDirectory $legacyDir }
    if ($Action -ne 'Prepare') { Initialize-InstallDirectory $homeDir }
    if ($Action -eq 'Driver') {
        . "$PSScriptRoot\VirtualDisplay.ps1"
        $existingRoot = Test-Path -LiteralPath $displayRoot
        try { Install-DisplayDriver $Source -Upgrade:$UpgradeDriver -SwitchPath:$UsePrivatePath }
        finally {
            if (!$existingRoot -and (Test-Path -LiteralPath $displayRoot)) { Remove-EmptyDirectory $displayRoot }
        }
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
    if ($upgrade -and $Action -ne 'Resume') {
        . "$PSScriptRoot\Upgrade.ps1"
        if ($Action -eq 'Prepare') {
            Test-LegacyLayout
            Write-Output 'LegacyInstall'
        } else {
            Move-LegacyInstall $services $folder
            exit 0
        }
    }
    if ($Action -eq 'Migrate') { throw '旧版程序目录在安装过程中已更改。' }
    if ($Action -eq 'Prepare') {
        . "$PSScriptRoot\VirtualDisplay.ps1"
        try { Write-DisplayStatus }
        catch { Write-Output "DisplayUnavailable=$($_.Exception.Message)" }
        Initialize-InstallDirectory $homeDir
    }
    if ($Action -eq 'Prepare' -and ($services | Where-Object {
        $_.Name -eq 'KivovikService' -and $_.State -eq 'Running'
    })) { Write-Output 'HostRunning' }
    Stop-HostProcesses $services
    if ($Action -in 'Remove','Keep') {
        . "$PSScriptRoot\VirtualDisplay.ps1"
        Remove-DisplayDriver -KeepPackage:$KeepDriver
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
