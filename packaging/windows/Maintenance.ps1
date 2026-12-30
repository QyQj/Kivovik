#Requires -RunAsAdministrator
param(
    [Parameter(Mandatory)][ValidateSet('Prepare','Stop','Resume','Remove','Keep','Driver','MigrateDisplay','Migrate','Firewall','ClientAccess')][string]$Action,
    [Parameter(Mandatory)][string]$InstallDir,
    [string]$Previous,
    [string]$Source,
    [version]$PackageVersion,
    [switch]$CheckDisplayDriver,
    [switch]$UpgradeDriver,
    [switch]$UsePrivatePath,
    [switch]$AllowFirewall,
    [ValidateSet('logon','stop-logon')][string]$LogonChange,
    [switch]$KeepDriver
)
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
$homeDir = [IO.Path]::GetFullPath($InstallDir).TrimEnd('\')
$legacyDir = if ($Previous) { [IO.Path]::GetFullPath($Previous).TrimEnd('\') } else { "$env:ProgramFiles\Kivovik.Startup" }
$upgrade = $Action -in 'Prepare','Stop','Migrate','Resume' -and $legacyDir -ne $homeDir -and
    (Test-Path -LiteralPath "$legacyDir\Kivovik.exe")
$bootSubkey = 'SOFTWARE\KivovikService'
$bootKey = "HKLM:\$bootSubkey"
$runKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$trayCommand = '"{0}\Kivovik.exe" --after-sign-in' -f $homeDir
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
    } elseif ($Previous -and $homeDir -eq $legacyDir) {
        # A registered, protected installation can be repaired even if the client is missing.
        return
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
        throw "目录所有者或继承权限不符合要求，请由管理员检查 $Path 。如目录为空且确认没有其他程序使用，请手动移走该目录后重试。"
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
        if ($upgrade -or ($Action -eq 'ClientAccess' -and $Previous)) { $paths += "$legacyDir\Kivovik.exe" }
        if ($actions.Count -ne 1 -or $actions.Item(1).Path -notin $paths -or
            $actions.Item(1).Arguments -ne '--after-sign-in') {
            throw 'Unexpected Kivovik - Desktop task.'
        }
        if ($Action -eq 'Prepare') {
            $principal = $task.Definition.Principal.UserId
            if ($principal -notmatch '^S-1-') {
                $principal = [Security.Principal.NTAccount]::new($principal).Translate([Security.Principal.SecurityIdentifier]).Value
            }
            if ($principal -ne [Security.Principal.WindowsIdentity]::GetCurrent().User.Value) {
                throw '请使用原托盘自启帐户升级，以便迁移该用户的登录任务。'
            }
        }
        return $folder
    }
}
function ConvertTo-ClientOwner($Value) {
    if ($Value -isnot [string] -or [string]::IsNullOrWhiteSpace($Value)) {
        throw '开机访问配置缺少有效的 Owner，请先由原管理帐户修复开机设置。'
    }
    try { [Security.Principal.SecurityIdentifier]::new($Value) }
    catch [ArgumentException] { throw '开机访问配置的 Owner 不是有效的 Windows 帐户标识，请先修复开机设置。' }
}
function Assert-ClientAccess {
    $configured = if (Test-Path -LiteralPath $bootKey) {
        $settings = Get-ItemProperty -LiteralPath $bootKey
        ConvertTo-ClientOwner $settings.Owner
    }
    if (!$LogonChange) { return }
    $owner = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
    $session = [Diagnostics.Process]::GetCurrentProcess().SessionId
    $shell = Get-CimInstance Win32_Process -Filter "Name='explorer.exe' AND SessionId=$session" | Select-Object -First 1
    if (!$shell -or (Invoke-CimMethod -InputObject $shell -MethodName GetOwnerSid).Sid -ne $owner) {
        throw '请在当前登录帐户下使用同一帐户的管理员权限更改托盘自启。'
    }
    if ($configured -and $null -eq $settings.Unattended -and $configured.Value -ne $owner) {
        throw '请使用原管理帐户迁移旧版开机设置。'
    }
}
function Set-LogonStart([bool]$Enable, [switch]$CheckOnly) {
    $existing = if (Test-Path -LiteralPath $runKey) {
        (Get-Item -LiteralPath $runKey).GetValue('Kivovik')
    }
    $previousCommand = '"{0}\Kivovik.exe" --after-sign-in' -f $legacyDir
    if ($existing -and $existing -ne $trayCommand -and (!$Previous -or $existing -ne $previousCommand)) {
        if ($Enable) { throw '另一程序路径已使用 Kivovik 自启项，请先核对。' }
        return
    }
    if (!$Enable) {
        if ($existing -and !$CheckOnly) { Remove-ItemProperty -LiteralPath $runKey -Name Kivovik }
        return
    }
    if ($existing -eq $trayCommand) { return }
    if ($trayCommand.Length -gt 260) { throw '程序路径过长，无法设置托盘自启。' }
    if ($CheckOnly) { return }
    if (!(Test-Path -LiteralPath $runKey)) { New-Item -Path $runKey | Out-Null }
    New-ItemProperty -LiteralPath $runKey -Name Kivovik -Value $trayCommand -PropertyType String -Force | Out-Null
}
function Disable-LegacyListener {
    if (!(Test-Path -LiteralPath $bootKey)) { return }
    $settings = Get-ItemProperty -LiteralPath $bootKey
    if ($null -eq $settings.Unattended -and $null -ne $settings.Enabled) {
        $service = Get-ManagedServices | Where-Object Name -eq 'KivovikService'
        if ($service) { Set-Service -Name KivovikService -StartupType Disabled }
        foreach ($group in 'peers','identity') {
            $path = Join-Path $bootKey $group
            if (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path -Recurse -Force }
        }
        New-ItemProperty -LiteralPath $bootKey -Name Unattended -Value 0 -PropertyType DWord -Force | Out-Null
        if ($settings.Enabled -eq 1) { Write-Output 'LegacyListenerDisabled' }
    }
    foreach ($name in 'LogonEnabled','Enabled') {
        if ($null -ne $settings.$name) { Remove-ItemProperty -LiteralPath $bootKey -Name $name }
    }
}
function Update-ClientAccess {
    $folder = Get-LogonFolder
    $rights = [Security.AccessControl.RegistryRights]::QueryValues -bor
        [Security.AccessControl.RegistryRights]::ReadPermissions -bor
        [Security.AccessControl.RegistryRights]::ChangePermissions
    $key = [Microsoft.Win32.Registry]::LocalMachine.OpenSubKey(
        $bootSubkey, [Microsoft.Win32.RegistryKeyPermissionCheck]::ReadWriteSubTree, $rights)
    if ($key) {
        try {
            $sid = ConvertTo-ClientOwner ($key.GetValue('Owner'))
            # No inheritance. Machine identity and authorization subkeys stay restricted.
            $acl = $key.GetAccessControl([Security.AccessControl.AccessControlSections]::Access)
            $rule = [Security.AccessControl.RegistryAccessRule]::new(
                $sid, [Security.AccessControl.RegistryRights]::QueryValues, [Security.AccessControl.AccessControlType]::Allow)
            $acl.AddAccessRule($rule)
            $key.SetAccessControl($acl)
        } finally { $key.Dispose() }
    }
    if ($LogonChange) { Set-LogonStart ($LogonChange -eq 'logon') }
    if ($folder) { $folder.DeleteTask('Kivovik - Desktop',0) }
    Disable-LegacyListener
}
function Resume-HostService($Services) {
    $service = $Services | Where-Object Name -eq 'KivovikService'
    if (!$service -or $service.StartMode -eq 'Disabled') {
        throw '远程连接服务缺失或已禁用，请在被控机连接页重新开启“无人值守”。'
    }
    Start-Service -Name KivovikService
    # The service reports Running before it binds the control port.
    $until = [DateTime]::UtcNow.AddSeconds(15)
    do {
        $listener = Get-CimInstance Win32_Service -Filter "Name='KivovikService'"
        if (!$listener -or $listener.State -eq 'Stopped') { throw '远程连接服务启动后退出，请检查 Windows 系统事件日志。' }
        if ($listener.ProcessId -and (Get-NetTCPConnection -State Listen | Where-Object {
            $_.LocalPort -eq 47980 -and $_.OwningProcess -eq $listener.ProcessId
        })) { return }
        Start-Sleep -Milliseconds 250
    } while ([DateTime]::UtcNow -lt $until)
    throw '远程连接服务未能监听 TCP 47980，请检查端口是否被占用。'
}
function Stop-HostProcesses($Services) {
    $clientPaths = @("$homeDir\Kivovik.exe")
    if ($upgrade) { $clientPaths += "$legacyDir\Kivovik.exe" }
    foreach ($client in Get-Process -Name Kivovik -ErrorAction SilentlyContinue) {
        if ($client.Path -notin $clientPaths) { continue }
        if ($client.SessionId -ne [Diagnostics.Process]::GetCurrentProcess().SessionId) {
            throw "Kivovik 正在其他 Windows 会话中运行，请在会话 $($client.SessionId) 退出托盘程序后重试。"
        }
        if (!$client.WaitForExit(15000)) { throw 'Kivovik 未能在 15 秒内退出，请从托盘退出后重试。' }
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
    while (Get-Process -Name KivovikStream,KivovikDisplay,KivovikUser,KivovikWorker,KivovikService -ErrorAction SilentlyContinue) {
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
    $ini = "$root\Kivovik\Kivovik.ini"
    if (Test-Path -LiteralPath $ini -PathType Leaf) { Remove-Item -LiteralPath $ini -Force }
    Remove-Logs "$root\Kivovik\logs"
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
    Set-LogonStart $false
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
    if ($Action -in 'Prepare','ClientAccess') {
        Assert-ClientAccess
        if ($Action -eq 'Prepare' -and $LogonChange) { Set-LogonStart ($LogonChange -eq 'logon') -CheckOnly }
    }
    if ($upgrade) { Initialize-InstallDirectory $legacyDir }
    if ($Action -ne 'Prepare') { Initialize-InstallDirectory $homeDir }
    if ($Action -eq 'ClientAccess') {
        Update-ClientAccess
        exit 0
    }
    if ($Action -eq 'Firewall') {
        & "$PSScriptRoot\Firewall.ps1" -InstallDir $homeDir -Enabled $AllowFirewall.IsPresent
        exit 0
    }
    if ($Action -in 'Driver','MigrateDisplay') {
        . "$PSScriptRoot\VirtualDisplay.ps1"
        $existingRoot = Test-Path -LiteralPath $displayRoot
        try {
            if ($Action -eq 'MigrateDisplay') { Move-DisplayConfiguration }
            else { Install-DisplayDriver $Source -Upgrade:$UpgradeDriver -SwitchPath:$UsePrivatePath }
        } finally {
            if (!$existingRoot -and (Test-Path -LiteralPath $displayRoot)) { Remove-EmptyDirectory $displayRoot }
        }
        exit 0
    }
    $services = @(Get-ManagedServices)
    if ($Action -eq 'Resume') {
        Resume-HostService $services
        exit 0
    }
    $folder = Get-LogonFolder
    if ($upgrade -and $Action -in 'Prepare','Migrate') {
        . "$PSScriptRoot\Upgrade.ps1"
        if ($Action -eq 'Prepare') {
            Test-LegacyLayout
            Write-Output 'LegacyInstall'
        } else {
            Move-LegacyInstall $services
            exit 0
        }
    }
    if ($Action -eq 'Migrate') { throw '旧版程序目录在安装过程中已更改。' }
    if ($Action -eq 'Prepare') {
        if ($CheckDisplayDriver) {
            . "$PSScriptRoot\VirtualDisplay.ps1"
            try { Write-DisplayStatus }
            catch { Write-Output "DisplayUnavailable=$($_.Exception.Message)" }
        }
        Initialize-InstallDirectory $homeDir
        exit 0
    }
    if ($Action -eq 'Stop' -and ($services | Where-Object {
        $_.Name -eq 'KivovikService' -and $_.State -eq 'Running'
    })) { Write-Output 'HostRunning' }
    Stop-HostProcesses $services
    if ($Action -in 'Remove','Keep') {
        . "$PSScriptRoot\VirtualDisplay.ps1"
        & "$PSScriptRoot\Firewall.ps1" -InstallDir $homeDir -Enabled $false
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
