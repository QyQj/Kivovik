$ErrorActionPreference = 'Stop'
$source = Get-Content -Raw -Encoding UTF8 "$PSScriptRoot\..\packaging\windows\VirtualDisplay.ps1"
# Load the functions without elevation and replace native calls before executing any driver code.
$source = $source.Replace('& "$env:SystemRoot\System32\pnputil.exe"', 'Invoke-MockDriver')
if ($source -match 'pnputil\.exe') { throw 'Unmocked driver command' }
. ([scriptblock]::Create(($source -replace '^#Requires[^\n]*', '')))
$driverRecord = 'mock:record'
$vendor = 'mock:vendor'
$displayKey = 'mock:key'
$displayRoot = 'mock:root'
$displayPath = 'mock:private'
$oldDisplayPath = 'mock:old'
$driver = @{ Driver = 'oem4.inf'; OriginalFileName = 'mock:\MttVDD.inf'; ProviderName = 'MikeTheTech'; Version = $targetVersion }
function Get-DisplayDriver { if ($installed) { [pscustomobject]$driver } }
function Test-OtherDisplay { $shared }
function Get-PnpDevice {}
function Remove-Item($Path) { $items.Remove($Path) }
function Remove-ItemProperty { throw 'Unexpected registry removal' }
function Backup-DisplayDriver { throw 'Unexpected backup' }
function Initialize-InstallDirectory { if ($unsafeRoot) { throw 'Unsafe root' } }
function Assert-Directory { if ($unsafe) { throw 'Unsafe directory' } }
function Get-ChildItem { if ($occupied) { 'existing.xml' } }
function Test-Path([Alias('LiteralPath')]$Path) { $items.ContainsKey($Path) }
function Get-ItemProperty($Path) { $items[$Path] }
function Invoke-MockDriver {
    if ($args[0] -ne '/add-driver' -or $installed) { throw "Unexpected driver operation $args" }
    $script:installed = $true
    $script:LASTEXITCODE = 0
}
function New-Item($Path, $Type) {
    if ($items.ContainsKey($Path)) { throw "Duplicate $Path" }
    $items[$Path] = @{}
    if ($fault -eq $Path) { throw 'Interrupted' }
}
function Set-ItemProperty($Path, $Name, $Value) {
    if ($fault -eq $Name -or $fault -eq "$Name=$Value") { throw 'Interrupted' }
    $items[$Path][$Name] = $Value
}
function Assert-Failure([scriptblock]$Action, $Expected) {
    try { & $Action } catch { if ($_.Exception.Message -like $Expected) { return }; throw }
    throw "Expected $Expected"
}

foreach ($stage in $driverRecord,'Published','Original','Added','PreviousPath',$displayPath,'VDDPATH') {
    $items = @{ $displayKey = @{ VDDPATH = 'external' }; $vendor = @{} }
    $installed = $true
    $fault = $stage
    Assert-Failure { Install-DisplayDriver mock -SwitchPath } 'Interrupted'
    $fault = ''
    if ((Write-DisplayStatus) -ne 'ExternalConfig') { throw "Lost confirmation at $stage" }
    Assert-Failure { Install-DisplayDriver mock } '*未切换*'
    Install-DisplayDriver mock -SwitchPath
    if ((Write-DisplayStatus) -ne 'DisplayConfigured') { throw "Not complete at $stage" }
    $record = $items[$driverRecord]
    if (!$items.ContainsKey($displayPath) -or $items[$displayKey].VDDPATH -ne $displayPath -or
        $record.PreviousPath -ne 'external' -or $record.Added -ne 0) { throw "Retry failed at $stage" }
    Remove-DisplayDriver
    if ($items[$displayKey].VDDPATH -ne 'external' -or !$installed) { throw "Lost original configuration at $stage" }
}
foreach ($stage in 'Configured=0',$vendor,'CreatedVendor',$displayKey,'CreatedKey','Configured=1') {
    $items = @{}
    $installed = $false
    $fault = $stage
    Assert-Failure { Install-DisplayDriver mock } 'Interrupted'
    $fault = ''
    if (Write-DisplayStatus) { throw "Premature completion at $stage" }
    Install-DisplayDriver mock
    if ($items[$driverRecord].Added -ne 1 -or $items[$driverRecord].Configured -ne 1 -or
        $items[$driverRecord].PreviousPath -or (Write-DisplayStatus) -ne 'DisplayConfigured') {
        throw "Lost driver ownership at $stage"
    }
}

$items[$displayKey].VDDPATH = 'external'
Assert-Failure { Install-DisplayDriver mock -SwitchPath } '*外部更改*'
$items[$driverRecord].Configured = 0
$items[$displayKey].VDDPATH = $null
$shared = $true
Assert-Failure { Install-DisplayDriver mock } '*其他 MttVDD*'
$shared = $false
$unsafeRoot = $true
Assert-Failure { Install-DisplayDriver mock } 'Unsafe root'
$unsafeRoot = $false
$unsafe = $true
Assert-Failure { Install-DisplayDriver mock } 'Unsafe directory'
$unsafe = $false
$occupied = $true
Assert-Failure { Install-DisplayDriver mock } '*未覆盖*'
$occupied = $false
$items[$driverRecord].Published = 'oem3.inf'
Assert-Failure { Install-DisplayDriver mock } '*驱动已变更*'

$items[$driverRecord] = @{ Published = $driver.Driver; Original = $driver.OriginalFileName }
if ((Remove-DisplayDriver) -ne 'DisplayShared') { throw 'An incomplete record does not prove ownership' }
foreach ($path in $oldDisplayPath,$displayPath) {
    $items[$path] = @{}
    $items[$displayKey].VDDPATH = $path
    if ((Write-DisplayStatus) -ne 'DisplayConfigured') { throw "Legacy path $path" }
}
$items[$driverRecord].Added = 0
$items[$displayKey].VDDPATH = $null
Install-DisplayDriver mock
if ((Write-DisplayStatus) -ne 'DisplayConfigured') { throw 'Incomplete legacy record' }
$items = @{}
$driver.Version = '1.0'
Assert-Failure { Install-DisplayDriver mock } '*未确认旧驱动升级*'
Assert-Failure { Install-DisplayDriver mock -Upgrade } 'Unexpected backup'
if ($items.Count) { throw 'Failed backup changed configuration' }
'Virtual display retries passed.'
