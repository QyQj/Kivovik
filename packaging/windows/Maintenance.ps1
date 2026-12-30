#Requires -RunAsAdministrator
param(
    [Parameter(Mandatory)][ValidateSet('Prepare','Stop','Resume','Remove','Keep','Driver','Hid','MigrateDisplay','Migrate','Firewall','ClientAccess')][string]$Action,
    [Parameter(Mandatory)][string]$InstallDir,
    [string]$Previous,
    [string]$Source,
    [version]$PackageVersion,
    [string]$DisplayVersion,
    [switch]$CheckDisplayDriver,
    [switch]$UpgradeDriver,
    [switch]$UsePrivatePath,
    [switch]$AllowFirewall,
    [ValidateSet('logon','stop-logon')][string]$LogonChange,
    [switch]$KeepDriver,
    [switch]$LocalHidSign,
    [switch]$KeepHidPackage
)
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
$homeDir = [IO.Path]::GetFullPath($InstallDir).TrimEnd('\')
$serviceDir = Join-Path ([Environment]::GetFolderPath('CommonProgramFiles')) 'Kivovik'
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
        throw "目录不存在或使用了文件链接，请检查 $Path 。"
    }
}
function Assert-InstallPath {
    if ($homeDir -notmatch '^[a-z]:\\.+' -or $homeDir -match '[\[\]"]' -or
        [IO.DriveInfo]::new($homeDir.Substring(0,3)).DriveType -ne 'Fixed') {
        throw '请选择本地固定磁盘上的独立安装目录。'
    }
    $data = Join-Path ([Environment]::GetFolderPath('CommonApplicationData')) 'Kivovik'
    if ($upgrade -and ($legacyDir -eq $serviceDir -or $legacyDir.StartsWith("$serviceDir\",'OrdinalIgnoreCase') -or
        $serviceDir.StartsWith("$legacyDir\",'OrdinalIgnoreCase'))) {
        throw '旧版程序目录与系统组件目录重叠，请先移除旧版并保留设置。'
    }
    foreach ($other in @($data,$serviceDir) + @(if ($upgrade) { $legacyDir })) {
        if ($homeDir -eq $other -or $homeDir.StartsWith("$other\",'OrdinalIgnoreCase') -or
            $other.StartsWith("$homeDir\",'OrdinalIgnoreCase')) { throw '安装目录不能与系统组件、数据或旧版目录重叠。' }
    }
    for ($parent = [IO.Directory]::GetParent($homeDir); $parent; $parent = $parent.Parent) {
        if ($parent.Exists) { Assert-Directory $parent.FullName }
    }
    if (!(Test-Path -LiteralPath $homeDir)) { return }
    Assert-Directory $homeDir
    if (Test-Path -LiteralPath "$homeDir\Kivovik.exe" -PathType Leaf) {
        if ((Get-Item -LiteralPath "$homeDir\Kivovik.exe").VersionInfo.ProductName -eq 'Kivovik') { return }
    } elseif ($Previous -and $homeDir -eq $legacyDir) {
        # A registered installation can be repaired even if the client is missing.
        return
    }
    $unexpected = Get-ChildItem -LiteralPath $homeDir -Force |
        Where-Object Name -NotIn 'VirtualDisplay','Kivovik.ini','logs' | Select-Object -First 1
    if ($unexpected) { throw '所选目录包含其他文件，请选择空目录或原 Kivovik 安装目录。' }
}
function Initialize-InstallDirectory([string]$Path) {
    try {
        [void][IO.Directory]::CreateDirectory($Path)
        Assert-Directory $Path
        $file = Join-Path $Path ([IO.Path]::GetRandomFileName())
        $stream = [IO.FileStream]::new($file, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write,
            [IO.FileShare]::None, 1, [IO.FileOptions]::DeleteOnClose)
        try { $stream.WriteByte(0) } finally { $stream.Dispose() }
    } catch {
        throw "无法写入安装目录，请检查磁盘空间或选择其他位置。$Path"
    }
}
function Get-ServiceCommand([string]$Directory, [string]$Name) {
    if ($Name -eq 'KivovikInput') { return '"{0}\KivovikWorker.exe" --input-relay' -f $Directory }
    return '"{0}\{1}.exe"' -f $Directory,$Name
}
function Get-ManagedServices {
    foreach ($name in 'KivovikService','KivovikWorker','KivovikInput') {
        $service = Get-CimInstance Win32_Service -Filter "Name='$name'"
        if (!$service) { continue }
        $account = if ($name -eq 'KivovikService') { 'NT SERVICE\KivovikService' } else { 'LocalSystem' }
        $paths = @(Get-ServiceCommand $serviceDir $name)
        # An aborted setup may restore the old listener only before the new runtime was deployed.
        if ($Action -in 'Prepare','Stop','Migrate','ClientAccess' -or
            ($Action -eq 'Resume' -and !(Test-Path -LiteralPath "$serviceDir\KivovikService.exe"))) {
            $paths += Get-ServiceCommand $homeDir $name
            if ($upgrade) { $paths += Get-ServiceCommand $legacyDir $name }
        }
        if ($service.StartName -ne $account -or $service.PathName -notin $paths) {
            throw "服务 $name 的启动路径或帐户不属于本次安装，请先检查服务配置。"
        }
        $service
    }
}
function Update-ServiceDirectory($Services) {
    foreach ($service in $Services) {
        $command = Get-ServiceCommand $serviceDir $service.Name
        if ($service.PathName -eq $command) { continue }
        $result = Invoke-CimMethod -InputObject $service -MethodName Change -Arguments @{ PathName = $command }
        if ($result.ReturnValue) { throw "无法更新 $($service.Name) 的服务路径。($($result.ReturnValue))" }
    }
}
function Remove-LegacyComponents([string]$Directory) {
    # An old Inno uninstaller identifies the scripts and service files in this layout.
    $uninstall = Join-Path $Directory 'unins000.exe'
    if (!(Test-Path -LiteralPath $uninstall -PathType Leaf) -or
        ([string](Get-Item -LiteralPath $uninstall).VersionInfo.ProductName).Trim() -ne 'Kivovik') { return }
    foreach ($name in 'KivovikService.exe','KivovikWorker.exe','KivovikStream.exe',
        'Maintenance.ps1','Firewall.ps1','VirtualDisplay.ps1','VirtualHid.ps1','VirtualHidTrust.ps1',
        'unins000.msg','unins000.dat','unins000.exe') {
        $path = Join-Path $Directory $name
        if (Test-Path -LiteralPath $path -PathType Leaf) { Remove-Item -LiteralPath $path -Force }
    }
}
function Install-InputRelay($Services) {
    $key = 'HKLM:\SYSTEM\CurrentControlSet\Services\KivovikInput'
    $existing = $Services | Where-Object Name -eq KivovikInput
    $owner = if ($existing) { (Get-ItemProperty -LiteralPath $key).Owner }
    if (!$owner) {
        $session = [Diagnostics.Process]::GetCurrentProcess().SessionId
        $shell = Get-CimInstance Win32_Process -Filter "Name='explorer.exe' AND SessionId=$session" | Select-Object -First 1
        if (!$shell) { throw '请在已登录的本机桌面安装虚拟键鼠。' }
        $owner = (Invoke-CimMethod -InputObject $shell -MethodName GetOwnerSid).Sid
    }
    $sid = [Security.Principal.SecurityIdentifier]::new([string]$owner).Value
    if (!$existing) {
        New-Service -Name KivovikInput -DisplayName 'Kivovik 虚拟键鼠' -StartupType Manual -BinaryPathName (Get-ServiceCommand $serviceDir KivovikInput) | Out-Null
    }
    New-ItemProperty -LiteralPath $key -Name Owner -Value $sid -PropertyType String -Force | Out-Null
    # Only the selected account can start and query this one-shot process.
    & "$env:SystemRoot\System32\sc.exe" sdset KivovikInput "D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;LCRP;;;$sid)"
    if ($LASTEXITCODE) { throw '无法设置虚拟键鼠服务权限。' }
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
            throw '“Kivovik - Desktop”登录任务指向其他程序，请先检查任务计划程序。'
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
        throw '开机访问配置缺少有效的管理帐户，请先由原管理帐户修复开机设置。'
    }
    try { [Security.Principal.SecurityIdentifier]::new($Value) }
    catch [ArgumentException] { throw '开机访问配置中的 Windows 帐户标识无效，请先修复开机设置。' }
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
function Test-UpgradeVersion([string]$Current, [string]$Next) {
    $pattern = '^(\d+\.\d+\.\d+)(?:-preview\.([1-9]\d*))?$'
    if ($Current -notmatch $pattern) { return $false }
    $installed = [version]$Matches[1]
    $preview = $Matches[2]
    if ($Next -notmatch $pattern) { return $false }
    $candidate = [version]$Matches[1]
    if ($installed -ne $candidate) { return $installed -lt $candidate }
    return $preview -and (!$Matches[2] -or [int]$preview -lt [int]$Matches[2])
}
function Write-UpgradeTargets($Services) {
    $directory = if ($upgrade) { $legacyDir } else { $homeDir }
    $program = Join-Path $directory 'Kivovik.exe'
    if (!(Test-Path -LiteralPath $program -PathType Leaf)) { return }
    $version = (Get-Item -LiteralPath $program).VersionInfo.FileVersion
    if (!(Test-UpgradeVersion $version $DisplayVersion)) { return }
    $trays = @(Get-Process -Name Kivovik -ErrorAction SilentlyContinue | Where-Object Path -EQ $program)
    if ($trays.Count) {
        $tray = $trays[0]
        if ($trays.Count -gt 1 -or $tray.SessionId -ne [Diagnostics.Process]::GetCurrentProcess().SessionId) {
            throw '请先退出其他 Windows 会话中的 Kivovik。'
        }
        $process = Get-CimInstance Win32_Process -Filter "ProcessId=$($tray.Id)"
        if ($process) {
            $owner = Invoke-CimMethod -InputObject $process -MethodName GetOwnerSid
            if ($owner.ReturnValue -eq 0 -and $owner.Sid -match '^S-1(-\d+)+$') {
                Write-Output "UpgradeOwner=$($owner.Sid)"
                Write-Output "UpgradeTray=$($tray.Id)"
            }
        }
    }
    $listener = $Services | Where-Object { $_.Name -eq 'KivovikService' -and $_.State -eq 'Running' }
    if ($listener -and $listener.ProcessId -and $listener.PathName -in @(
        (Get-ServiceCommand $directory KivovikService), (Get-ServiceCommand $serviceDir KivovikService)
    )) {
        Write-Output "UpgradeService=$($listener.ProcessId)"
    }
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
        if ([DateTime]::UtcNow -gt $until) { throw 'Kivovik 被控端进程仍在运行，请退出后重试。' }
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
            throw '服务帐户的配置目录异常，已停止清理。'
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
        if ($LASTEXITCODE) { throw "无法移除服务 $($service.Name)（错误代码 $LASTEXITCODE）。" }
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
    if (![Environment]::Is64BitProcess) { throw '请使用 64 位 Windows PowerShell。' }
    if ($Action -eq 'Prepare') {
        Assert-InstallPath
        Initialize-InstallDirectory $homeDir
        if (Test-Path -LiteralPath $serviceDir) { Assert-Directory $serviceDir }
    }
    if ($Action -in 'Prepare','ClientAccess') {
        Assert-ClientAccess
        if ($Action -eq 'Prepare' -and $LogonChange) { Set-LogonStart ($LogonChange -eq 'logon') -CheckOnly }
    }
    if ($upgrade) { Assert-Directory $legacyDir }
    if ($Action -ne 'Prepare' -and (Test-Path -LiteralPath $homeDir)) { Assert-Directory $homeDir }
    if ($Action -eq 'ClientAccess') {
        Update-ServiceDirectory @(Get-ManagedServices)
        if ($Previous -and $homeDir -eq $legacyDir) { Remove-LegacyComponents $homeDir }
        Update-ClientAccess
        exit 0
    }
    if ($Action -eq 'Firewall') {
        & "$PSScriptRoot\Firewall.ps1" -InstallDir $serviceDir -Enabled $AllowFirewall.IsPresent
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
    if ($Action -eq 'Hid') {
        . "$PSScriptRoot\VirtualHidTrust.ps1"
        . "$PSScriptRoot\VirtualHid.ps1"
        if ($LocalHidSign) {
            $payload = Join-Path $serviceDir 'KivovikHid'
            try { Install-VirtualHid -Source $payload -LocalSign }
            finally { Remove-VirtualHidCatalog -Source $payload }
        } else {
            Install-VirtualHid -Source $Source
        }
        Install-InputRelay $services
        exit 0
    }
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
        # Check any previous extraction before Setup writes into it or stops a live host.
        if ($LocalHidSign -and (Test-Path -LiteralPath "$serviceDir\KivovikHid")) {
            . "$PSScriptRoot\VirtualHidTrust.ps1"
            Assert-VirtualHidProtection "$serviceDir\KivovikHid" -Directory
            foreach ($item in Get-ChildItem -LiteralPath "$serviceDir\KivovikHid" -Force) {
                Assert-VirtualHidProtection $item.FullName
            }
        }
        Write-UpgradeTargets $services
        exit 0
    }
    if ($Action -eq 'Stop' -and ($services | Where-Object {
        $_.Name -eq 'KivovikService' -and $_.State -eq 'Running'
    })) { Write-Output 'HostRunning' }
    Stop-HostProcesses $services
    if ($Action -in 'Remove','Keep') {
        . "$PSScriptRoot\VirtualDisplay.ps1"
        & "$PSScriptRoot\Firewall.ps1" -InstallDir $serviceDir -Enabled $false
        . "$PSScriptRoot\VirtualHidTrust.ps1"
        . "$PSScriptRoot\VirtualHid.ps1"
        Remove-VirtualHid -KeepPackage:$KeepHidPackage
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
