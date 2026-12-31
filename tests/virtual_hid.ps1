param([ValidateSet('Hid','Display')][string]$Kind = 'Hid')
$ErrorActionPreference = 'Stop'
$source = Get-Content -Raw -Encoding UTF8 "$PSScriptRoot\..\packaging\windows\VirtualDriver.ps1"
# Compile the bindings but route every device operation to in-memory substitutes.
$source = $source.Replace('[KivovikDriverDevice]::', '[MockDriver]::')
$source = $source.Replace('& "$env:SystemRoot\System32\pnputil.exe"', 'Invoke-MockRemoval')
if ($source -match 'pnputil\.exe|\[KivovikDriverDevice\]::') { throw 'Unmocked driver command' }
. ([scriptblock]::Create(($source -replace '^#Requires[^\n]*', '')))
Initialize-VirtualDriverApi
$display = $Kind -eq 'Display'
$expectedRecord = "HKLM:\SOFTWARE\Kivovik.Virtual$Kind"
$expectedHardware = "ROOT\Kivovik$Kind"
$expectedClass = if ($display) { 'Display' } else { 'HIDClass' }
$expectedId = if ($display) { [guid]'4D36E968-E325-11CE-BFC1-08002BE10318' } else { [guid]'745A17A0-74D3-11D0-B6FE-00A0C90F57DA' }
$sampleInf = Get-Content -Raw -Encoding UTF8 "$PSScriptRoot\..\drivers\windows\virtual_$Kind\Kivovik$Kind.inf"
class MockDriver {
    static [bool] Trusted([string]$inf, [bool]$publisher) {
        return $script:trusted -and (!$script:needsPublisher -or $publisher)
    }
    static [string] Stage([string]$inf, [object]$added) {
        if ($script:failure -eq 'stage') { throw 'Stage error' }
        $added.Value = !$script:duplicate
        return (Add-MockPackage $script:requested).Driver
    }
    static [bool] Configure([string]$instance, [string]$hardware, [guid]$classId, [bool]$create, [bool]$remove) {
        if ($create -eq [bool]$script:node -or $hardware -ne $script:expectedHardware -or $classId -ne $script:expectedId -or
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
function Install-VirtualDriverTrust([string]$Kind, [string]$Source) {
    if ($Kind -ne $script:Kind) { throw 'Wrong signing identity' }
    if ($Source -ne 'mock') { throw 'Unexpected signing path' }
    $script:signCount++
    if ($failure -eq 'signing') { throw 'Signing error' }
    $cert = [Convert]::ToBase64String([byte[]]@($script:signCount))
    $script:certificates += $cert
    return $cert
}
function Remove-VirtualDriverTrust([string]$Kind, [string]$Certificate) {
    if ($Kind -ne $script:Kind) { throw 'Wrong cleanup identity' }
    if ($cleanupError) { throw 'Cleanup error' }
    if ($PSBoundParameters.ContainsKey('Certificate')) {
        if (!$Certificate -or $certificates -cnotcontains $Certificate) { throw 'Wrong certificate' }
        $script:certificates = @($certificates | Where-Object { $_ -cne $Certificate })
    } else { $script:certificates = @() }
}
# A stale Cert: view cannot see the publisher that was just added.
function Get-ChildItem {}
function Invoke-VirtualDriverCertificateStore($Operation, $Name, $Certificate) {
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
        ProviderName = 'Kivovik'; ClassName = $expectedClass; Version = $Version
        Driver = "oem$($script:packages.Count).inf"; OriginalFileName = "C:\cache\$Version\Kivovik$Kind.inf"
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
Assert-Failure { Install-VirtualDriver -Kind $Kind -Source mock } '*目录签名*'
$signatureStatus = 'Valid'
$trusted = $false
Assert-Failure { Install-VirtualDriver -Kind $Kind -Source mock } '*未受信任*'
if ($changes -or $packages.Count -or $items.Count) { throw 'Untrusted package accepted' }

$trusted = $true
$originalInf = $sampleInf
$sampleInf = $sampleInf.Replace('NTamd64','NTarm64')
Assert-Failure { Install-VirtualDriver -Kind $Kind -Source mock } '*无法识别*'
Assert-Failure { Install-VirtualDriver -Kind $Kind -Source mock -LocalSign } '*无法识别*'
if ($changes -or $packages.Count -or $items.Count -or $signCount) { throw 'Wrong architecture accepted' }
$sampleInf = $originalInf
$restart = $true
if ((Install-VirtualDriver -Kind $Kind -Source mock) -ne "Virtual${Kind}Restart" -or !$node -or !$items.Count) {
    throw 'Reboot was not communicated after device installation'
}
if ((Remove-VirtualDriver -Kind $Kind) -ne "Virtual${Kind}Restart" -or $removed.Count -or $items.Count) {
    throw 'Reboot pending while removing a package that is still in use'
}

Reset-Devices
Assert-Failure { Install-VirtualDriver -Kind $Kind -Source mock -LocalSign -ManagedOnly } '*安装记录*'
if ($signCount -or $changes -or $items.Count) { throw 'Automatic maintenance installed an unselected device' }

Install-VirtualDriver -Kind $Kind -Source mock -LocalSign
$original = $node.InstanceId
$node = $binding = $null
Install-VirtualDriver -Kind $Kind -Source mock -LocalSign -ManagedOnly
if ($node.InstanceId -ne $original -or $changes -ne 2 -or $signCount -ne 1) { throw 'Missing device was not repaired in place' }
$node.InstanceId = $binding.DeviceID = 'another'
Assert-Failure { Install-VirtualDriver -Kind $Kind -Source mock -ManagedOnly } '*外部管理*'
$node.InstanceId = $binding.DeviceID = $original
$foreign = Add-MockPackage '2.0.0.0'
$binding.InfName = $foreign.Driver
$binding.DriverVersion = $foreign.Version
Assert-Failure { Install-VirtualDriver -Kind $Kind -Source mock -ManagedOnly } '*外部管理*'
if ($changes -ne 2 -or $signCount -ne 1) { throw 'Automatic maintenance adopted an external device or binding' }

Reset-Devices
$interrupt = $true
Assert-Failure { Install-VirtualDriver -Kind $Kind -Source mock } '*Interrupted*'
$interrupt = $false
$original = $node.InstanceId
Install-VirtualDriver -Kind $Kind -Source mock
Install-VirtualDriver -Kind $Kind -Source mock
if ($changes -ne 2 -or $node.InstanceId -ne $original -or $packages.Count -ne 1) { throw 'Duplicate install' }
$requested = '2.0.0.0'
Install-VirtualDriver -Kind $Kind -Source mock
$requested = '1.0.0.0'
Install-VirtualDriver -Kind $Kind -Source mock
if ($changes -ne 3 -or $node.InstanceId -ne $original -or $binding.InfName -ne 'oem1.inf') { throw 'Bad upgrade' }
Remove-VirtualDriver -Kind $Kind
if ($node -or $items.Count -or ($removed -join ',') -ne 'oem0.inf,oem1.inf') { throw 'Owned package leak' }

Reset-Devices
Add-MockPackage '3.0.0.0' | Out-Null
Install-VirtualDriver -Kind $Kind -Source mock
if ($packages.Count -ne 1 -or !$node) { throw 'Newer external package replaced' }
Remove-VirtualDriver -Kind $Kind
if ($node -or $removed.Count) { throw 'External package removed' }

# WMI can retain the removed device's binding after the device has disappeared from PnP.
Reset-Devices
Install-VirtualDriver -Kind $Kind -Source mock -LocalSign
$lingerAfterRemoval = $true
$removalExit = 3010
$messages = @(Remove-VirtualDriver -Kind $Kind)
if ($messages -notcontains "Virtual${Kind}Restart") { throw '删除驱动包后未报告重启。' }
if ($removed.Count -ne 1 -or $certificates.Count) { throw '将已移除的本机实例误判为共用设备。' }

foreach ($case in 'keep','shared','changed','external','duplicate') {
    Reset-Devices
    Install-VirtualDriver -Kind $Kind -Source mock -LocalSign
    if ($case -eq 'external') { $items.Clear() }
    if ($case -eq 'shared') { $shared = @{ DeviceID = 'another'; InfName = $binding.InfName } }
    if ($case -eq 'changed') { $binding.InfName = 'oem88.inf' }
    if ($case -eq 'duplicate') {
        $other = [pscustomobject]@{ InstanceId = 'another'; HardwareID = @($expectedHardware) }
        Assert-Failure { Install-VirtualDriver -Kind $Kind -Source mock } '*其他匹配*'
    }
    if ($case -eq 'external') { Install-VirtualDriver -Kind $Kind -Source mock }
    Remove-VirtualDriver -Kind $Kind -KeepPackage:($case -eq 'keep') | Out-Null
    if ($removed.Count -or $certificates.Count -or [bool]$node -ne ($case -in 'changed','external')) {
        throw "Unsafe removal $case"
    }
    if ($case -eq 'keep') {
        $signatureStatus = 'NotTrusted'
        Assert-Failure { Install-VirtualDriver -Kind $Kind -Source mock -LocalSign } "*$($packages[0].Driver)*自签包*"
        if ($node -or $removed.Count -or $certificates.Count -or $signCount -ne 1) { throw 'Changed retained untrusted package' }
    }
}

# Immediately after reinstalling the package, WMI can have no entry at all for the current device.
Reset-Devices
$wmiMissing = $true
Install-VirtualDriver -Kind $Kind -Source mock -LocalSign
Install-VirtualDriver -Kind $Kind -Source mock -LocalSign
if ($changes -ne 1 -or $signCount -ne 1) { throw '重复安装了缺少 WMI 记录的正常设备。' }
Remove-VirtualDriver -Kind $Kind
if ($removed.Count -ne 1 -or $certificates.Count) { throw '未清理缺少 WMI 记录的设备。' }

# The local catalog is trusted even though Win32_PnPSignedDriver reports IsSigned=False.
Reset-Devices
$wmiSigned = $false
$needsPublisher = $true
Install-VirtualDriver -Kind $Kind -Source mock -LocalSign
$saved = $items[$expectedRecord].State
Install-VirtualDriver -Kind $Kind -Source mock -LocalSign
if (!$saved -or $items[$expectedRecord].State -cne $saved -or $changes -ne 1 -or $signCount -ne 1) {
    throw '修复安装重复签名或重新配置了正常运行的设备。'
}
$binding.IsSigned = $true
$signatureStatus = 'NotTrusted'
Assert-Failure { Install-VirtualDriver -Kind $Kind -Source mock -LocalSign } '*目录签名*'
$signatureStatus = 'Valid'
$trusted = $false
Assert-Failure { Install-VirtualDriver -Kind $Kind -Source mock -LocalSign } '*未受信任*'
if ($changes -ne 1 -or $signCount -ne 1) { throw '不可信的已绑定驱动被重新配置。' }

Reset-Devices
Install-VirtualDriver -Kind $Kind -Source mock -LocalSign
$binding.DeviceID = 'another'
Assert-Failure { Install-VirtualDriver -Kind $Kind -Source mock -LocalSign } '*绑定信息*'
Assert-Failure { Remove-VirtualDriver -Kind $Kind } '*绑定信息*'
if ($changes -ne 1 -or !$node -or $removed.Count -or !$certificates.Count) { throw 'Changed a device with ambiguous binding' }

foreach ($failure in 'wrongInf','wrongVersion','wrongInstance','wrongHardware','stopped') {
    Reset-Devices
    $expected = if ($failure -eq 'wrongInstance') { '*绑定信息*' } else { '*未能启动*' }
    Assert-Failure { Install-VirtualDriver -Kind $Kind -Source mock -LocalSign } $expected
}
Reset-Devices
$failure = 'storeSigner'
Assert-Failure { Install-VirtualDriver -Kind $Kind -Source mock -LocalSign } '*签名证书*'
if ($changes) { throw '已绑定使用错误证书的暂存包。' }
Remove-VirtualDriver -Kind $Kind
if ($removed.Count -ne 1 -or $certificates.Count) { throw '未能清理验证失败的暂存包。' }
$failure = $null

Reset-Devices
$interrupt = $true
Assert-Failure { Install-VirtualDriver -Kind $Kind -Source mock -LocalSign } '*Interrupted*'
$interrupt = $false
Install-VirtualDriver -Kind $Kind -Source mock -LocalSign -ManagedOnly
Install-VirtualDriver -Kind $Kind -Source mock -LocalSign -ManagedOnly
if ($changes -ne 2 -or $signCount -ne 1 -or $certificates.Count -ne 1) { throw 'Reconfigured an existing package' }
$requested = '1.0.0.1'
Install-VirtualDriver -Kind $Kind -Source mock -LocalSign -ManagedOnly
if ($signCount -ne 2 -or $certificates.Count -ne 2 -or $binding.DriverVersion -ne $requested) {
    throw 'Local upgrade failed'
}
$requested = '1.0.0.0'
Install-VirtualDriver -Kind $Kind -Source mock -LocalSign -ManagedOnly
if ($changes -ne 3 -or $binding.DriverVersion -ne '1.0.0.1') { throw 'Installed over a newer driver' }
Remove-VirtualDriver -Kind $Kind
if ($signCount -ne 2 -or $certificates.Count -or $removed.Count -ne 2) { throw 'Upgrade leaked a certificate' }

Reset-Devices
Add-MockPackage '3.0.0.0' | Out-Null
$signatureStatus = 'NotTrusted'
Assert-Failure { Install-VirtualDriver -Kind $Kind -Source mock -LocalSign } '*目录签名*'
$signatureStatus = 'Valid'
Install-VirtualDriver -Kind $Kind -Source mock -LocalSign
Remove-VirtualDriver -Kind $Kind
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
    Assert-Failure { Install-VirtualDriver -Kind $Kind -Source mock -LocalSign } $expected
    if ($signCount -ne 1 -or ($certificates -join ',') -ne 'earlier' -or $packages.Count -or $changes) {
        throw "Incorrect cleanup on $failure"
    }
    Remove-VirtualDriver -Kind $Kind
    if ($certificates.Count) { throw 'No device record, but certificate still trusted' }
}
$failure = $null

Reset-Devices
$duplicate = $true
Install-VirtualDriver -Kind $Kind -Source mock -LocalSign
if ($certificates.Count -or $signCount -ne 1) { throw 'Unused trust survived a staging conflict' }
Remove-VirtualDriver -Kind $Kind
if ($certificates.Count -or $removed.Count) { throw 'Adopted a concurrently staged package' }

Reset-Devices
Install-VirtualDriver -Kind $Kind -Source mock -LocalSign
$cleanupError = $true
Assert-Failure { Remove-VirtualDriver -Kind $Kind -KeepPackage } '*Cleanup error*'
if (!$items.Count -or !$certificates.Count) { throw 'Lost cleanup records after a failed uninstall' }
$cleanupError = $false
Remove-VirtualDriver -Kind $Kind -KeepPackage
if ($node -or $removed.Count -or $certificates.Count) { throw 'Kept local trust when preserving a driver package' }

Reset-Devices
$otherKind = if ($display) { 'Hid' } else { 'Display' }
$otherRecord = "HKLM:\SOFTWARE\Kivovik.Virtual$otherKind"
$other = [pscustomobject]@{ InstanceId = 'other'; HardwareID = @("ROOT\Kivovik$otherKind") }
$items[$otherRecord] = @{ State = 'Preserve' }
$packages = @([pscustomobject]@{
    ProviderName = 'Kivovik'; ClassName = if ($display) { 'HIDClass' } else { 'Display' }; Version = '2.0.0.0'
    Driver = 'oem0.inf'; OriginalFileName = "C:\cache\2.0.0.0\Kivovik$otherKind.inf"
})
$originalInf = $sampleInf
$sampleInf = $sampleInf.Replace($expectedHardware,"ROOT\Kivovik$otherKind")
Assert-Failure { Install-VirtualDriver -Kind $Kind -Source mock -LocalSign } '*无法识别*'
$sampleInf = $originalInf -replace '(?m)^ClassGuid=.+$', 'ClassGuid={00000000-0000-0000-0000-000000000000}'
Assert-Failure { Install-VirtualDriver -Kind $Kind -Source mock -LocalSign } '*无法识别*'
$sampleInf = $originalInf
Install-VirtualDriver -Kind $Kind -Source mock -LocalSign
if ($signCount -ne 1 -or !$items[$expectedRecord].State -or $binding.InfName -ne 'oem1.inf') { throw 'Wrong package selected' }
$saved = $items[$expectedRecord].State
$items[$expectedRecord].State = $saved.Replace("Kivovik$Kind","Kivovik$otherKind")
Assert-Failure { Remove-VirtualDriver -Kind $Kind } '*安装记录不完整*'
if (!$node -or $removed.Count -or !$certificates.Count) { throw 'Acted on a mismatched ownership record' }
$items[$expectedRecord].State = $saved
Remove-VirtualDriver -Kind $Kind
if ($removed.Count -ne 1 -or $removed[0] -ne 'oem1.inf' -or $items[$otherRecord].State -ne 'Preserve') {
    throw 'Other device or package removed'
}

Write-Output "Virtual $Kind installation tests passed."
