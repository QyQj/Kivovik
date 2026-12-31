$ErrorActionPreference = 'Stop'
$source = Get-Content -Raw -Encoding UTF8 "$PSScriptRoot\..\packaging\windows\Maintenance.ps1"
$ast = [scriptblock]::Create($source).Ast
foreach ($name in 'Resume-HostService','Test-UpgradeVersion','Write-UpgradeTargets','Get-ServiceCommand','Get-ManagedServices','Update-ServiceDirectory',
    'Assert-Directory','Assert-InstallPath','Initialize-InstallDirectory','Update-HostRestore','ConvertTo-ClientOwner') {
    $definition = $ast.Find({
        param($node)
        $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq $name
    }, $true)
    . ([scriptblock]::Create($definition.Extent.Text))
}

if (!(Test-UpgradeVersion '0.6.3' '0.6.4-preview.1') -or
    !(Test-UpgradeVersion '0.6.4-preview.9' '0.6.4-preview.10') -or
    !(Test-UpgradeVersion '0.6.4-preview.1' '0.6.4') -or
    (Test-UpgradeVersion '0.6.4' '0.6.4') -or
    (Test-UpgradeVersion '0.6.4' '0.6.4-preview.2') -or
    (Test-UpgradeVersion '0.6.4-preview.3' '0.6.4-preview.2') -or
    (Test-UpgradeVersion 'bad' '0.6.4')) { throw 'Incorrect upgrade notification eligibility' }

$service = [pscustomobject]@{ Name = 'KivovikService'; StartMode = 'Auto'; State = 'Stopped'; ProcessId = 42 }
$polls = 0
function Start-Service($Name) {
    if ($Name -ne $service.Name -or $service.StartMode -eq 'Disabled') { throw 'Unexpected service start' }
    $service.State = 'Running'
}
function Get-CimInstance($ClassName, $Filter) { $service }
function Get-NetTCPConnection($State) {
    if ($State -ne 'Listen') { throw 'Expected listening sockets' }
    $script:polls++
    [pscustomobject]@{ LocalPort = 47980; OwningProcess = 43 }
    [pscustomobject]@{ LocalPort = 47981; OwningProcess = 42 }
    if ($script:polls -ge 2) { [pscustomobject]@{ LocalPort = 47980; OwningProcess = 42 } }
}

Resume-HostService @($service)
if ($service.State -ne 'Running' -or $polls -ne 2) { throw 'Expected the service to own TCP 47980' }
$service.StartMode = 'Disabled'
$service.State = 'Stopped'
try {
    Resume-HostService @($service)
    throw 'Disabled service was accepted'
} catch {
    if ($_.Exception.Message -notlike '*禁用*') { throw }
}

# Each Stop or Resume starts a new maintenance process. Only the simulated registry survives.
& {
    $bootKey = 'mock:KivovikService'
    $settings = @{ Owner = 'S-1-5-21-31-32-33-1001'; Unattended = 1 }
    function Test-Path($LiteralPath) { $LiteralPath -eq $bootKey }
    function Get-ItemProperty($LiteralPath) { $settings }
    function New-ItemProperty($LiteralPath, $Name, $Value, $PropertyType, [switch]$Force) {
        if ($LiteralPath -ne $bootKey -or $Name -ne 'SetupRestoreOwner' -or $PropertyType -ne 'String') { throw 'Unexpected write' }
        $settings[$Name] = $Value
    }
    function Remove-ItemProperty($LiteralPath, $Name) {
        if ($LiteralPath -ne $bootKey -or $Name -ne 'SetupRestoreOwner') { throw 'Unexpected cleanup' }
        $settings.Remove($Name)
    }
    $service.StartMode = 'Auto'
    $Action = 'Stop'
    if (Update-HostRestore @($service)) { throw 'Manually stopped listener was selected' }
    $Action = 'Resume'
    Update-HostRestore @($service)
    if ($service.State -ne 'Stopped') { throw 'Authorization alone restarted the listener' }

    $service.State = 'Running'
    $Action = 'Stop'
    if ((Update-HostRestore @($service)) -ne 'HostRunning' -or $settings.SetupRestoreOwner -ne $settings.Owner) {
        throw 'Missing durable intent before stopping the service'
    }
    $service.State = 'Stopped'
    # Abort during Migrate or ClientAccess. A retry must wait for successful migration.
    if ((Update-HostRestore @($service)) -or !$settings.SetupRestoreOwner) { throw 'Lost or prematurely armed recovery' }
    $Action = 'Resume'
    & {
        function Get-NetTCPConnection($State) {
            if ($service.State -ne 'Running') { throw 'Expected a started listener' }
            $service.State = 'Stopped'
            throw 'Simulated bind failure'
        }
        try { Update-HostRestore @($service); throw 'Failed listener was accepted' }
        catch { if ($_.Exception.Message -ne 'Simulated bind failure') { throw } }
    }
    $Action = 'Stop'
    if ((Update-HostRestore @($service)) -or !$settings.SetupRestoreOwner) { throw 'Failed resume consumed the pending request' }
    $Action = 'Resume'
    Update-HostRestore @($service)
    if ($service.State -ne 'Running' -or $settings.SetupRestoreOwner) { throw 'Retry did not complete recovery' }

    $Action = 'Stop'
    Update-HostRestore @($service) | Out-Null
    $service.State = 'Stopped'
    $Action = 'Resume'
    $settings.Owner = 'S-1-5-21-31-32-33-1002'
    Update-HostRestore @($service)
    $settings.Owner = $settings.SetupRestoreOwner
    foreach ($value in '1', $null, 0) {
        $settings.Unattended = $value
        Update-HostRestore @($service)
    }
    if ($service.State -ne 'Stopped' -or $settings.SetupRestoreOwner) { throw 'Wrong owner or revoked access was accepted' }
    $Action = 'Stop'
    $settings.Remove('Unattended')
    $settings.Enabled = 1
    $service.State = 'Running'
    if ((Update-HostRestore @($service)) -or $settings.SetupRestoreOwner) { throw 'Legacy listener selected for recovery' }
}

# The installer must accept an ordinary user-owned directory without changing its ACL.
$Action = 'Prepare'
$legacyServiceDir = Join-Path ([Environment]::GetFolderPath('CommonProgramFiles')) 'Kivovik'
$splitInstall = $false
$homeDir = Join-Path ([IO.Path]::GetTempPath()) ('Kivovik 安装 ' + [guid]::NewGuid().ToString('N'))
$upgrade = $false
$other = $null
try {
    Assert-InstallPath
    Initialize-InstallDirectory $homeDir
    $before = (Get-Acl -LiteralPath $homeDir).Sddl
    Assert-InstallPath
    Initialize-InstallDirectory $homeDir
    if ((Get-Acl -LiteralPath $homeDir).Sddl -ne $before -or (Get-ChildItem -LiteralPath $homeDir -Force)) {
        throw 'The write check changed the existing directory or left a file'
    }
    $other = Join-Path $homeDir 'other.txt'
    [IO.File]::WriteAllText($other, 'preserve')
    try { Assert-InstallPath; throw 'Unrelated file was ignored' }
    catch { if ($_.Exception.Message -notlike '*其他文件*') { throw } }
    try { Initialize-InstallDirectory $other; throw 'File accepted as a directory' }
    catch { if ($_.Exception.Message -notlike '*无法写入*') { throw } }
    if ([IO.File]::ReadAllText($other) -ne 'preserve') { throw 'Overwrote an unrelated file' }
} finally {
    if ($other) { [IO.File]::Delete($other) }
    if ([IO.Directory]::Exists($homeDir)) { [IO.Directory]::Delete($homeDir) }
}
foreach ($scope in 'LocalApplicationData','CommonApplicationData') {
    $homeDir = Join-Path ([Environment]::GetFolderPath($scope)) 'Kivovik'
    try { Assert-InstallPath; throw "Accepted $scope as the install directory" }
    catch { if ($_.Exception.Message -notlike '*重叠*') { throw } }
}
$homeDir = Join-Path $legacyServiceDir 'tls'
try { Assert-InstallPath; throw 'Overlapping client and service paths accepted' }
catch { if ($_.Exception.Message -notlike '*重叠*') { throw } }

$upgrade = $true
$legacyDir = $legacyServiceDir
$homeDir = Join-Path ([IO.Path]::GetTempPath()) 'client'
try { Assert-InstallPath; throw 'Overlapping legacy and service paths accepted' }
catch { if ($_.Exception.Message -notlike '*重叠*') { throw } }

# Service and process changes below use only simulated records.
$homeDir = 'C:\Program Files\Kivovik'
$legacyDir = 'D:\Apps\Kivovik'
$upgrade = $false
$DisplayVersion = '0.6.4-preview.2'
$fileVersion = '0.6.4-preview.1'
$sid = 'S-1-5-21-31-32-33-1001'
$client = [pscustomobject]@{ Id = 43; SessionId = [Diagnostics.Process]::GetCurrentProcess().SessionId; Path = "$homeDir\Kivovik.exe" }
$splitInstall = $true
$listener = [pscustomobject]@{ Name = 'KivovikService'; State = 'Running'; ProcessId = 42; StartName = 'NT SERVICE\KivovikService'; PathName = ('"{0}\KivovikService.exe"' -f $legacyServiceDir) }
$relay = [pscustomobject]@{ Name = 'KivovikInput'; State = 'Stopped'; StartName = 'LocalSystem'; PathName = ('"{0}\KivovikWorker.exe" --input-relay' -f $legacyServiceDir) }
function Test-Path($LiteralPath, $PathType) {
    $LiteralPath -eq "$homeDir\Kivovik.exe" -or $LiteralPath -eq "$homeDir\KivovikService.exe"
}
function Get-Item($LiteralPath) { [pscustomobject]@{ VersionInfo = @{ FileVersion = $fileVersion } } }
function Get-Process($Name) { $client }
function Get-CimInstance($ClassName, $Filter) {
    if ($ClassName -eq 'Win32_Process' -and $Filter -eq 'ProcessId=43') { return $client }
    if ($Filter -eq "Name='KivovikService'") { return $listener }
    if ($Filter -eq "Name='KivovikInput'") { return $relay }
}
$serviceChanges = 0
function Invoke-CimMethod($InputObject, $MethodName, $Arguments) {
    if ($MethodName -eq 'Change') {
        $script:serviceChanges++
        $InputObject.PathName = $Arguments.PathName
        return [pscustomobject]@{ ReturnValue = 0 }
    }
    if ($InputObject -ne $client -or $MethodName -ne 'GetOwnerSid') { throw 'Unexpected process query' }
    [pscustomobject]@{ ReturnValue = 0; Sid = $sid }
}
$services = @(Get-ManagedServices)
if ($services.Count -ne 2 -or $services[1].Name -ne 'KivovikInput') { throw 'Missing input service ownership check' }
if ((Write-UpgradeTargets $services) -join ',' -ne "UpgradeOwner=$sid,UpgradeTray=43,UpgradeService=42") {
    throw 'Upgrade did not select the running tray and listener'
}
$Action = 'Resume'
try { Get-ManagedServices | Out-Null; throw 'Resumed an unmigrated service from Common Files' }
catch { if ($_.Exception.Message -notlike '*不属于本次安装*') { throw } }
Update-ServiceDirectory $services
Update-ServiceDirectory @(Get-ManagedServices)
if ($serviceChanges -ne 2 -or $listener.PathName -ne ('"{0}\KivovikService.exe"' -f $homeDir) -or
    $relay.PathName -ne ('"{0}\KivovikWorker.exe" --input-relay' -f $homeDir)) {
    throw 'Expected both registered service commands to move exactly once'
}
$splitInstall = $false
$client.Path = "$legacyDir\Kivovik.exe"
if ((Write-UpgradeTargets $services) -ne 'UpgradeService=42') { throw 'Unexpected tray from another directory' }
$listener.State = 'Stopped'
if (Write-UpgradeTargets $services) { throw 'Unexpected notification to a stopped service' }
$listener.State = 'Running'
$fileVersion = $DisplayVersion
if (Write-UpgradeTargets $services) { throw 'Same-version repair must not send an upgrade' }
$Action = 'Prepare'
$relay.PathName = Get-ServiceCommand $legacyServiceDir KivovikInput
try { Get-ManagedServices | Out-Null; throw 'Adopted an unregistered Common Files service' }
catch { if ($_.Exception.Message -notlike '*不属于本次安装*') { throw } }
$upgrade = $true
$relay.PathName = Get-ServiceCommand $legacyDir KivovikInput
Update-ServiceDirectory @(Get-ManagedServices)
if ($serviceChanges -ne 3 -or $relay.PathName -ne (Get-ServiceCommand $homeDir KivovikInput)) {
    throw 'Previous single-directory service was not migrated'
}
$relay.PathName = '"C:\Elsewhere\KivovikWorker.exe" --input-relay'
try {
    Get-ManagedServices | Out-Null
    throw 'Unexpected adoption of another input service'
} catch {
    if ($_.Exception.Message -notlike '*不属于本次安装*') { throw }
}
Write-Output 'Host resume and upgrade target tests passed.'
