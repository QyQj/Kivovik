$ErrorActionPreference = 'Stop'
$source = Get-Content -Raw -Encoding UTF8 "$PSScriptRoot\..\packaging\windows\VirtualHid.ps1"
# Compile the bindings but route every device operation to in-memory substitutes.
$source = $source.Replace('[KivovikHidDevice]::', '[MockHid]::')
$source = $source.Replace('& "$env:SystemRoot\System32\pnputil.exe"', 'Invoke-MockRemoval')
if ($source -match 'pnputil\.exe|\[KivovikHidDevice\]::') { throw 'Unmocked driver command' }
. ([scriptblock]::Create(($source -replace '^#Requires[^\n]*', '')))
Initialize-VirtualHidApi
$hidRecord = 'mock:hid'
$sampleInf = Get-Content -Raw -Encoding UTF8 "$PSScriptRoot\..\drivers\windows\virtual_hid\KivovikHid.inf"
class MockHid {
    static [bool] Trusted([string]$inf, [bool]$publisher) {
        return $script:trusted -and (!$script:needsPublisher -or $publisher)
    }
    static [string] Stage([string]$inf, [object]$added) {
        if ($script:failure -eq 'stage') { throw 'Stage error' }
        $added.Value = !$script:duplicate
        return (Add-MockPackage $script:requested).Driver
    }
    static [bool] Configure([string]$instance, [string]$hardware, [bool]$create, [bool]$remove) {
        if ($create -eq [bool]$script:node -or $hardware -ne $script:hidHardware -or
            (!$create -and $script:node.InstanceId -ne $instance)) { throw 'Wrong device' }
        $script:changes++
        if ($remove) {
            if ($script:lingerAfterRemoval) { $script:shared = $script:binding }
            $script:node = $script:binding = $null
        } else {
            $script:node = [pscustomobject]@{ InstanceId = $instance; HardwareID = @($hardware); Status = 'OK' }
            if ($script:interrupt) { throw 'Interrupted' }
            $script:binding = [pscustomobject]@{
                InfName = $script:packages[-1].Driver; DeviceID = $instance
                DriverVersion = $script:packages[-1].Version; IsSigned = $script:wmiSigned
            }
            switch ($script:failure) {
                'wrongInf' { $script:binding.InfName = 'oem88.inf' }
                'wrongVersion' { $script:binding.DriverVersion = '9.9.9.9' }
                'wrongInstance' { $script:binding.DeviceID = 'another' }
                'wrongHardware' {
                    $script:node.HardwareID = @('ROOT\Other')
                    $script:node | Add-Member -NotePropertyName CompatibleID -NotePropertyValue @($hardware)
                }
                'stopped' { $script:node.Status = 'Error' }
            }
        }
        return $script:restart
    }
}
function Get-Item($LiteralPath) {
    [pscustomobject]@{ Attributes = 0; PSIsContainer = $LiteralPath -notmatch '\.(cat|inf|dll|exe)$' }
}
function Get-Content($LiteralPath) {
    $version = if ($LiteralPath -match '\\(\d+\.\d+\.\d+\.\d+)\\') { $Matches[1] } else { $requested }
    if ($failure -eq 'version' -and $signCount) { $version = '9.9.9.9' }
    $sampleInf -replace '(?m)^DriverVer=.+$', "DriverVer=12/30/2026,$version"
}
function Get-AuthenticodeSignature($LiteralPath) {
    $wrongStoreSigner = $failure -eq 'storeSigner' -and $LiteralPath -like 'C:\cache\*'
    $value = if ($failure -eq 'signer' -or $wrongStoreSigner) { 99 } else { $signCount }
    [pscustomobject]@{ Status = $signatureStatus; SignerCertificate = @{RawData = [byte[]]@($value)} }
}
function Install-VirtualHidTrust([string]$Source) {
    if ($Source -ne 'mock') { throw 'Unexpected signing path' }
    $script:signCount++
    if ($failure -eq 'signing') { throw 'Signing error' }
    $cert = [Convert]::ToBase64String([byte[]]@($script:signCount))
    $script:certificates += $cert
    return $cert
}
function Remove-VirtualHidTrust([string]$Certificate) {
    if ($cleanupError) { throw 'Cleanup error' }
    if ($PSBoundParameters.ContainsKey('Certificate')) {
        if (!$Certificate -or $certificates -cnotcontains $Certificate) { throw 'Wrong certificate' }
        $script:certificates = @($certificates | Where-Object { $_ -cne $Certificate })
    } else { $script:certificates = @() }
}
# A stale Cert: view cannot see the publisher that was just added.
function Get-ChildItem {}
function Invoke-VirtualHidCertificateStore($Operation, $Name, $Certificate) {
    if ($Operation -ne 'Contains' -or $Name -ne 'TrustedPublisher') { throw 'Unexpected store access' }
    return $script:certificates -ccontains [Convert]::ToBase64String($Certificate.RawData)
}
function Start-Sleep {}
function Get-WindowsDriver { $script:packages }
function Get-PnpDevice { $script:node; $script:other }
function Get-PnpDeviceProperty($InstanceId, $KeyName) {
    $binding = $script:binding
    if (!$binding) { return }
    if ($InstanceId -ne $script:node.InstanceId -or $KeyName -notcontains 'DEVPKEY_Device_DriverInfPath' -or
        $KeyName -notcontains 'DEVPKEY_Device_DriverVersion') { throw 'Unexpected binding lookup' }
    [pscustomobject]@{ InstanceId=$binding.DeviceID; KeyName='DEVPKEY_Device_DriverInfPath'; Data=$binding.InfName }
    [pscustomobject]@{ InstanceId=$binding.DeviceID; KeyName='DEVPKEY_Device_DriverVersion'; Data=$binding.DriverVersion }
}
function Get-CimInstance { if (!$wmiMissing) { $script:binding }; $script:shared }
function Test-Path($Path) { $items.ContainsKey($Path) }
function Get-ItemProperty($Path) { $items[$Path] }
function New-Item($Path) { $items[$Path] = @{} }
function Remove-Item($Path) { $items.Remove($Path) }
function Set-ItemProperty($Path, $Name, $Value) { $items[$Path][$Name] = $Value }
function Invoke-MockRemoval {
    if ($args.Count -ne 2 -or $args[0] -ne '/delete-driver') { throw "Unexpected removal $args" }
    $script:removed += $args[1]
    $script:LASTEXITCODE = $removalExit
}
function Add-MockPackage($Version) {
    $p = [pscustomobject]@{
        ProviderName = 'Kivovik'; ClassName = 'HIDClass'; Version = $Version
        Driver = "oem$($script:packages.Count).inf"; OriginalFileName = "C:\cache\$Version\KivovikHid.inf"
    }
    $script:packages += $p
    return $p
}
function Assert-Failure([scriptblock]$Action, $Expected) {
    try { & $Action } catch { if ($_.Exception.Message -like $Expected) { return }; throw }
    throw "Expected $Expected"
}
function Reset-Devices {
    $script:items = @{}
    $script:node = $script:binding = $script:shared = $script:other = $null
    $script:removed = $script:packages = @()
    $script:requested = '1.0.0.0'
    $script:removalExit = $script:signCount = $script:changes = 0
    $script:certificates = @()
    $script:signatureStatus = 'Valid'
    $script:trusted = $script:wmiSigned = $true
    $script:needsPublisher = $false
    $script:duplicate = $script:cleanupError = $false
    $script:wmiMissing = $script:lingerAfterRemoval = $script:restart = $false
}

Reset-Devices
$signatureStatus = 'NotSigned'
Assert-Failure { Install-VirtualHid mock } '*目录签名*'
$signatureStatus = 'Valid'
$trusted = $false
Assert-Failure { Install-VirtualHid mock } '*未受信任*'
if ($changes -or $packages.Count -or $items.Count) { throw 'Untrusted package accepted' }

$trusted = $true
$originalInf = $sampleInf
$sampleInf = $sampleInf.Replace('NTamd64','NTarm64')
Assert-Failure { Install-VirtualHid mock } '*无法识别*'
Assert-Failure { Install-VirtualHid mock -LocalSign } '*无法识别*'
if ($changes -or $packages.Count -or $items.Count -or $signCount) { throw 'Wrong architecture accepted' }
$sampleInf = $originalInf
$restart = $true
if ((Install-VirtualHid mock) -ne 'VirtualHidRestart' -or !$node -or !$items.Count) {
    throw 'Reboot was not communicated after device installation'
}
if ((Remove-VirtualHid) -ne 'VirtualHidRestart' -or $removed.Count -or $items.Count) {
    throw 'Reboot pending while removing a package that is still in use'
}

Reset-Devices
$interrupt = $true
Assert-Failure { Install-VirtualHid mock } '*Interrupted*'
$interrupt = $false
$original = $node.InstanceId
Install-VirtualHid mock
Install-VirtualHid mock
if ($changes -ne 2 -or $node.InstanceId -ne $original -or $packages.Count -ne 1) { throw 'Duplicate install' }
$requested = '2.0.0.0'
Install-VirtualHid mock
$requested = '1.0.0.0'
Install-VirtualHid mock
if ($changes -ne 3 -or $node.InstanceId -ne $original -or $binding.InfName -ne 'oem1.inf') { throw 'Bad upgrade' }
Remove-VirtualHid
if ($node -or $items.Count -or ($removed -join ',') -ne 'oem0.inf,oem1.inf') { throw 'Owned package leak' }

Reset-Devices
Add-MockPackage '3.0.0.0' | Out-Null
Install-VirtualHid mock
if ($packages.Count -ne 1 -or !$node) { throw 'Newer external package replaced' }
Remove-VirtualHid
if ($node -or $removed.Count) { throw 'External package removed' }

# WMI can retain the removed device's binding after the device has disappeared from PnP.
Reset-Devices
Install-VirtualHid mock -LocalSign
$lingerAfterRemoval = $true
$removalExit = 3010
$messages = @(Remove-VirtualHid)
if ($messages -notcontains 'VirtualHidRestart') { throw '删除驱动包后未报告重启。' }
if ($removed.Count -ne 1 -or $certificates.Count) { throw '将已移除的本机实例误判为共用设备。' }

foreach ($case in 'keep','shared','changed','external','duplicate') {
    Reset-Devices
    Install-VirtualHid mock -LocalSign
    if ($case -eq 'external') { $items.Clear() }
    if ($case -eq 'shared') { $shared = @{ DeviceID = 'another'; InfName = $binding.InfName } }
    if ($case -eq 'changed') { $binding.InfName = 'oem88.inf' }
    if ($case -eq 'duplicate') {
        $other = [pscustomobject]@{ InstanceId = 'another'; HardwareID = @($hidHardware) }
        Assert-Failure { Install-VirtualHid mock } '*其他匹配*'
    }
    if ($case -eq 'external') { Install-VirtualHid mock }
    Remove-VirtualHid -KeepPackage:($case -eq 'keep') | Out-Null
    if ($removed.Count -or $certificates.Count -or [bool]$node -ne ($case -in 'changed','external')) {
        throw "Unsafe removal $case"
    }
}

# Immediately after reinstalling the package, WMI can have no entry at all for the current device.
Reset-Devices
$wmiMissing = $true
Install-VirtualHid mock -LocalSign
Install-VirtualHid mock -LocalSign
if ($changes -ne 1 -or $signCount -ne 1) { throw '重复安装了缺少 WMI 记录的正常设备。' }
Remove-VirtualHid
if ($removed.Count -ne 1 -or $certificates.Count) { throw '未清理缺少 WMI 记录的设备。' }

# The local catalog is trusted even though Win32_PnPSignedDriver reports IsSigned=False.
Reset-Devices
$wmiSigned = $false
$needsPublisher = $true
Install-VirtualHid mock -LocalSign
$saved = $items[$hidRecord].State
Install-VirtualHid mock -LocalSign
if (!$saved -or $items[$hidRecord].State -cne $saved -or $changes -ne 1 -or $signCount -ne 1) {
    throw '修复安装重复签名或重新配置了正常运行的设备。'
}
$binding.IsSigned = $true
$signatureStatus = 'NotTrusted'
Assert-Failure { Install-VirtualHid mock -LocalSign } '*目录签名*'
$signatureStatus = 'Valid'
$trusted = $false
Assert-Failure { Install-VirtualHid mock -LocalSign } '*未受信任*'
if ($changes -ne 1 -or $signCount -ne 1) { throw '不可信的已绑定驱动被重新配置。' }

foreach ($failure in 'wrongInf','wrongVersion','wrongInstance','wrongHardware','stopped') {
    Reset-Devices
    Assert-Failure { Install-VirtualHid mock -LocalSign } '*未能启动*'
}
Reset-Devices
$failure = 'storeSigner'
Assert-Failure { Install-VirtualHid mock -LocalSign } '*签名证书*'
if ($changes) { throw '已绑定使用错误证书的暂存包。' }
Remove-VirtualHid
if ($removed.Count -ne 1 -or $certificates.Count) { throw '未能清理验证失败的暂存包。' }
$failure = $null

Reset-Devices
$interrupt = $true
Assert-Failure { Install-VirtualHid mock -LocalSign } '*Interrupted*'
$interrupt = $false
Install-VirtualHid mock -LocalSign
Install-VirtualHid mock -LocalSign
if ($signCount -ne 1 -or $certificates.Count -ne 1) { throw 'Re-signed an existing package' }
if ($sampleInf -notmatch '(?m)^DriverVer=[0-9/]+,(\S+)') { throw 'Missing driver version' }
$requested = $Matches[1]
Install-VirtualHid mock -LocalSign
if ($signCount -ne 2 -or $certificates.Count -ne 2 -or $binding.DriverVersion -ne $requested) {
    throw 'Local upgrade failed'
}
$requested = '1.0.0.0'
Install-VirtualHid mock -LocalSign
Remove-VirtualHid
if ($signCount -ne 2 -or $certificates.Count -or $removed.Count -ne 2) { throw 'Upgrade leaked a certificate' }

Reset-Devices
Add-MockPackage '3.0.0.0' | Out-Null
$signatureStatus = 'NotTrusted'
Assert-Failure { Install-VirtualHid mock -LocalSign } '*目录签名*'
$signatureStatus = 'Valid'
Install-VirtualHid mock -LocalSign
Remove-VirtualHid
if ($signCount -or $removed.Count) { throw 'Adopted an external package' }

foreach ($failure in 'signing','stage','signature','publisher','signer','version') {
    Reset-Devices
    $certificates = @('earlier')
    $expected = switch ($failure) {
        'signing'   { '*Signing error*' }
        'stage'     { '*Stage error*' }
        'signature' { $signatureStatus = 'NotTrusted'; '*目录签名*' }
        'publisher' { $trusted = $false; '*未受信任*' }
        'signer'    { '*签名证书*' }
        'version'   { '*版本*' }
    }
    Assert-Failure { Install-VirtualHid mock -LocalSign } $expected
    if ($signCount -ne 1 -or ($certificates -join ',') -ne 'earlier' -or $packages.Count -or $changes) {
        throw "Incorrect cleanup on $failure"
    }
    Remove-VirtualHid
    if ($certificates.Count) { throw 'No device record, but certificate still trusted' }
}
$failure = $null

Reset-Devices
$duplicate = $true
Install-VirtualHid mock -LocalSign
if ($certificates.Count -or $signCount -ne 1) { throw 'Unused trust survived a staging conflict' }
Remove-VirtualHid
if ($certificates.Count -or $removed.Count) { throw 'Adopted a concurrently staged package' }

Reset-Devices
Install-VirtualHid mock -LocalSign
$cleanupError = $true
Assert-Failure { Remove-VirtualHid -KeepPackage } '*Cleanup error*'
if (!$items.Count -or !$certificates.Count) { throw 'Lost cleanup records after a failed uninstall' }
$cleanupError = $false
Remove-VirtualHid -KeepPackage
if ($node -or $removed.Count -or $certificates.Count) { throw 'Kept a local certificate under /KEEPHID' }
Write-Output 'Virtual HID installation tests passed.'
