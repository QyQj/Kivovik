#Requires -RunAsAdministrator
param(
    [Parameter(Mandatory)][ValidateSet('Prepare','Stop','Resume','Remove','Keep','Display','Hid','Migrate','Firewall','ClientAccess')][string]$Action,
    [Parameter(Mandatory)][string]$InstallDir,
    [string]$Previous,
    [version]$PackageVersion,
    [string]$DisplayVersion,
    [switch]$LocalSign,
    [switch]$ManagedOnly,
    [switch]$AllowFirewall,
    [ValidateSet('logon','stop-logon')][string]$LogonChange,
    [switch]$KeepDisplayPackage,
    [switch]$KeepHidPackage
)
$ErrorActionPreference = 'Stop'
[Console]::OutputEncoding = [Text.UTF8Encoding]::new($false)
$homeDir = [IO.Path]::GetFullPath($InstallDir).TrimEnd('\')
$legacyServiceDir = Join-Path ([Environment]::GetFolderPath('CommonProgramFiles')) 'Kivovik'
$splitInstall = [Microsoft.Win32.Registry]::GetValue('HKEY_LOCAL_MACHINE\SOFTWARE\Kivovik', 'ServiceDirectory', $null) -eq $legacyServiceDir
$legacyDir = if ($Previous) { [IO.Path]::GetFullPath($Previous).TrimEnd('\') } else { $homeDir }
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
    if ($upgrade -and ($legacyDir -eq $legacyServiceDir -or $legacyDir.StartsWith("$legacyServiceDir\",'OrdinalIgnoreCase') -or
        $legacyServiceDir.StartsWith("$legacyDir\",'OrdinalIgnoreCase'))) {
        throw '旧版程序目录与系统组件目录重叠，请先移除旧版并保留设置。'
    }
    $clientData = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'Kivovik'
    foreach ($other in @($data,$clientData,$legacyServiceDir) + @(if ($upgrade) { $legacyDir })) {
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
    $unexpected = Get-ChildItem -LiteralPath $homeDir -Force | Select-Object -First 1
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
        $paths = @(Get-ServiceCommand $homeDir $name)
        # On cancellation the previous service can still own the listener until its replacement is installed.
        if ($Action -in 'Prepare','Stop','Migrate','ClientAccess' -or
            ($Action -eq 'Resume' -and !(Test-Path -LiteralPath "$homeDir\KivovikService.exe"))) {
            if ($splitInstall) { $paths += Get-ServiceCommand $legacyServiceDir $name }
            elseif ($upgrade) { $paths += Get-ServiceCommand $legacyDir $name }
        }
        if ($service.StartName -ne $account -or $service.PathName -notin $paths) {
            throw "服务 $name 的启动路径或帐户不属于本次安装，请先检查服务配置。"
        }
        $service
    }
}
function Update-ServiceDirectory($Services) {
    foreach ($service in $Services) {
        $command = Get-ServiceCommand $homeDir $service.Name
        if ($service.PathName -eq $command) { continue }
        $result = Invoke-CimMethod -InputObject $service -MethodName Change -Arguments @{ PathName = $command }
        if ($result.ReturnValue) { throw "无法更新 $($service.Name) 的服务路径。($($result.ReturnValue))" }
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
        New-Service -Name KivovikInput -DisplayName 'Kivovik 虚拟键鼠' -StartupType Manual -BinaryPathName (Get-ServiceCommand $homeDir KivovikInput) | Out-Null
    }
    New-ItemProperty -LiteralPath $key -Name Owner -Value $sid -PropertyType String -Force | Out-Null
    # Only the selected account can start and query this one-shot process.
    & "$env:SystemRoot\System32\sc.exe" sdset KivovikInput "D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;LCRP;;;$sid)"
    if ($LASTEXITCODE) { throw '无法设置虚拟键鼠服务权限。' }
}
function ConvertTo-ClientOwner($Value) {
    if ($Value -isnot [string] -or [string]::IsNullOrWhiteSpace($Value)) {
        throw '开机访问配置缺少有效的管理帐户，请先由原管理帐户修复开机设置。'
    }
    try { [Security.Principal.SecurityIdentifier]::new($Value) }
    catch [ArgumentException] { throw '开机访问配置中的 Windows 帐户标识无效，请先修复开机设置。' }
}
function Assert-ClientAccess {
    if (Test-Path -LiteralPath $bootKey) {
        [void](ConvertTo-ClientOwner (Get-ItemProperty -LiteralPath $bootKey).Owner)
    }
    if (!$LogonChange) { return }
    $owner = [Security.Principal.WindowsIdentity]::GetCurrent().User.Value
    $session = [Diagnostics.Process]::GetCurrentProcess().SessionId
    $shell = Get-CimInstance Win32_Process -Filter "Name='explorer.exe' AND SessionId=$session" | Select-Object -First 1
    if (!$shell -or (Invoke-CimMethod -InputObject $shell -MethodName GetOwnerSid).Sid -ne $owner) {
        throw '请在当前登录帐户下使用同一帐户的管理员权限更改托盘自启。'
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
function Update-ClientAccess {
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
    # The new profile is independent. Never restart a listener with the previous identity.
    if ($splitInstall -and (Test-Path -LiteralPath $bootKey)) {
        $settings = Get-ItemProperty -LiteralPath $bootKey
        if ($settings.Unattended -eq 1) {
            if (Get-Service -Name KivovikService -ErrorAction SilentlyContinue) {
                Set-Service -Name KivovikService -StartupType Disabled
            }
            Set-ItemProperty -LiteralPath $bootKey -Name Unattended -Value 0
            Write-Output 'LegacyListenerDisabled'
        }
        if ($settings.SetupRestoreOwner) { Remove-ItemProperty -LiteralPath $bootKey -Name SetupRestoreOwner }
    }
}
function Update-HostRestore($Services) {
    if (!(Test-Path -LiteralPath $bootKey)) { return }
    $settings = Get-ItemProperty -LiteralPath $bootKey
    if ($settings.Unattended -isnot [int]) { return }
    if ($settings.Unattended -eq 0 -and $null -ne $settings.SetupRestoreOwner) {
        Remove-ItemProperty -LiteralPath $bootKey -Name SetupRestoreOwner
    }
    if ($settings.Unattended -ne 1) { return }
    $owner = (ConvertTo-ClientOwner $settings.Owner).Value
    if ($Action -eq 'Stop') {
        if ($Services | Where-Object { $_.Name -eq 'KivovikService' -and $_.State -eq 'Running' }) {
            # Persist before stopping. Only this run may resume on cancellation before migration.
            New-ItemProperty -LiteralPath $bootKey -Name SetupRestoreOwner -Value $owner -PropertyType String -Force | Out-Null
            Write-Output 'HostRunning'
        }
    } elseif ($Action -eq 'Resume' -and $settings.SetupRestoreOwner -is [string] -and $settings.SetupRestoreOwner -eq $owner) {
        Resume-HostService $Services
        Remove-ItemProperty -LiteralPath $bootKey -Name SetupRestoreOwner
    }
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
    $listenerDir = if ($splitInstall) { $legacyServiceDir } else { $directory }
    if ($listener -and $listener.ProcessId -and $listener.PathName -eq (Get-ServiceCommand $listenerDir KivovikService)) {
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
    $root = Join-Path ([Environment]::GetFolderPath('LocalApplicationData')) 'Kivovik'
    if (!(Test-Path -LiteralPath $root)) { return }
    Assert-Directory $root
    foreach ($ini in 'Kivovik.ini','default.ini') {
        $file = Join-Path $root $ini
        if (Test-Path -LiteralPath $file -PathType Leaf) { Remove-Item -LiteralPath $file -Force }
    }
    Remove-Logs "$root\logs"
    $cache = "$root\cache"
    if (Test-Path -LiteralPath $cache) {
        Assert-Directory $cache
        foreach ($file in Get-ChildItem -LiteralPath $cache -Force -File) {
            if ($file.Name -match '^(video-encoders\.cache|qtpipelinecache-[\w-]+)$') {
                Remove-Item -LiteralPath $file.FullName -Force
            }
        }
        Remove-EmptyDirectory $cache
    }
    Remove-EmptyDirectory $root
}
function Remove-Logs([string]$Path) {
    if (!(Test-Path -LiteralPath $Path)) { return }
    Assert-Directory $Path
    foreach ($file in Get-ChildItem -LiteralPath $Path -File -Force) {
        if ($file.Name -match '^((service|stream)-)?(host|controller)(-udp|-mouse|-mouse-wire)?\.jsonl(\.\d+)?$') {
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
function Remove-Host($Services) {
    Set-LogonStart $false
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
        if ($splitInstall -and (Test-Path -LiteralPath $legacyServiceDir)) { Assert-Directory $legacyServiceDir }
        if (Test-Path -LiteralPath "$homeDir\Uninstall") { Assert-Directory "$homeDir\Uninstall" }
    }
    if ($Action -in 'Prepare','ClientAccess') {
        Assert-ClientAccess
        if ($Action -eq 'Prepare' -and $LogonChange) { Set-LogonStart ($LogonChange -eq 'logon') -CheckOnly }
    }
    if ($upgrade) { Assert-Directory $legacyDir }
    if ($Action -ne 'Prepare' -and (Test-Path -LiteralPath $homeDir)) { Assert-Directory $homeDir }
    if ($Action -eq 'ClientAccess') {
        Update-ServiceDirectory @(Get-ManagedServices)
        Update-ClientAccess
        exit 0
    }
    if ($Action -eq 'Firewall') {
        & "$PSScriptRoot\Firewall.ps1" -InstallDir $homeDir -Enabled $AllowFirewall.IsPresent
        exit 0
    }
    if ($Action -in 'Hid','Display','Remove','Keep') {
        . "$PSScriptRoot\VirtualDriverTrust.ps1"
        . "$PSScriptRoot\VirtualDriver.ps1"
    }
    $services = @(Get-ManagedServices)
    if ($Action -in 'Hid','Display') {
        $payload = Join-Path $PSScriptRoot "Kivovik$Action"
        try {
            Install-VirtualDriver -Kind $Action -Source $payload -LocalSign:$LocalSign -ManagedOnly:$ManagedOnly
        } finally {
            if ($LocalSign) { Remove-VirtualDriverCatalog -Kind $Action -Source $payload }
        }
        if ($Action -eq 'Hid') { Install-InputRelay $services }
        exit 0
    }
    if ($Action -eq 'Resume') {
        Update-HostRestore $services
        exit 0
    }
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
        Write-UpgradeTargets $services
        exit 0
    }
    if ($Action -eq 'Stop') { Update-HostRestore $services }
    Stop-HostProcesses $services
    if ($Action -in 'Remove','Keep') {
        & "$PSScriptRoot\Firewall.ps1" -InstallDir $homeDir -Enabled $false
        Remove-VirtualDriver -Kind Hid -KeepPackage:$KeepHidPackage
        Remove-VirtualDriver -Kind Display -KeepPackage:$KeepDisplayPackage
        Remove-Host $services
        if ($Action -eq 'Remove') { Remove-ClientData }
        $data = "$env:SystemRoot\ServiceProfiles\KivovikService\AppData\Local\Kivovik"
        if (Test-Path -LiteralPath $data) {
            Assert-Directory $data
            Remove-Logs "$data\logs"
            Remove-EmptyDirectory $data
        }
        Remove-ServiceProfile
    }
} catch {
    [Console]::Error.WriteLine($_.Exception.Message)
    exit 1
}
