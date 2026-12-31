using namespace System.Security.Cryptography
using namespace System.Security.Cryptography.X509Certificates
using namespace System.Security.Cryptography.Pkcs

param([ValidateSet('Hid','Display')][string]$Kind = 'Hid')
$ErrorActionPreference = 'Stop'
$expectedRecord = "HKLM:\SOFTWARE\Kivovik.Virtual${Kind}Trust"
$subject = if ($Kind -eq 'Hid') { 'HID' } else { 'Display' }
if ($PSVersionTable.PSEdition -eq 'Desktop') { Add-Type -AssemblyName System.Security }
$code = Get-Content -Raw -Encoding UTF8 "$PSScriptRoot\..\packaging\windows\VirtualDriverTrust.ps1"
$code = $code.Replace('$PSScriptRoot\Kivovik$Kind','Test:\Kivovik$Kind').Replace('& "$Source\Kivovik${Kind}Sign.exe"', 'Invoke-TestSigner')
$code = $code.Replace('[X509Store]::new','[MockDriverStore]::new').Replace('[IO.File]::Open','[MockDriverStore]::CreateCatalog')
if ($code -match 'X509Store|IO\.File\]|& "\$Source') { throw 'Unmocked system operation' }
. ([scriptblock]::Create($code))

# Exercise the real CMS and certificate parsing. Keep file, trust store and registry writes in memory.
class MockDriverStore {
    [string]$Name
    [bool]$Writable
    [object[]]$Certificates = @()
    MockDriverStore([string]$name, [StoreLocation]$location) {
        if ($location -ne 'LocalMachine') { throw 'Unexpected store location' }
        $this.Name = $name
    }
    [void] Open([OpenFlags]$mode) {
        if ($mode -notin 'ReadOnly','ReadWrite') { throw 'Unexpected store mode' }
        $this.Writable = $mode -eq 'ReadWrite'
        foreach ($path in $script:certs.Keys) {
            if ($path -like "Cert:\LocalMachine\$($this.Name)\*") {
                $entry = [X509Certificate2]::new($script:certs[$path])
                if ($path -eq $script:changedPublisher) {
                    $entry | Add-Member -Force -NotePropertyName $script:changedField -NotePropertyValue $script:changedValue
                }
                $this.Certificates += $entry
            }
        }
    }
    [void] Add([X509Certificate2]$cert) {
        if (!$this.Writable) { throw 'Attempted to write a read-only store' }
        if ($this.Name -eq $script:ignoreAdd) { return }
        if (!$script:ledger.ContainsKey($cert.Thumbprint)) { throw 'Missing ownership record' }
        if ($this.Name -eq $script:failStore) { throw 'Insertion failed' }
        $script:certs["Cert:\LocalMachine\$($this.Name)\$($cert.Thumbprint)"] = [X509Certificate2]::new($cert.RawData)
    }
    [void] Remove([X509Certificate2]$cert) {
        if (!$this.Writable) { throw 'Attempted to write a read-only store' }
        $path = "Cert:\LocalMachine\$($this.Name)\$($cert.Thumbprint)"
        if ($path -eq $script:failRemoval) { throw 'Removal failed' }
        if ($path -eq $script:ignoreRemoval) { return }
        $script:certs[$path].Dispose()
        $script:certs.Remove($path)
    }
    [void] Dispose() {}
    static [IO.MemoryStream] CreateCatalog([string]$path, [string]$mode, [string]$access, [string]$share) {
        if ($mode -ne 'CreateNew' -or $path -ne $script:catPath -or $script:cat) { throw 'Unsafe catalog destination' }
        $script:cat = [IO.MemoryStream]::new()
        return $script:cat
    }
}

function New-TestSignature([switch]$Ca, [string]$Label = $subject) {
    $key = [RSACng]::new(2048)
    try {
        $request = [CertificateRequest]::new("CN=Kivovik Local $Label 11223344556677881122334455667788",
            $key,[HashAlgorithmName]::SHA256,[RSASignaturePadding]::Pkcs1)
        $request.CertificateExtensions.Add([X509BasicConstraintsExtension]::new($Ca.IsPresent,$false,0,$true))
        $request.CertificateExtensions.Add([X509KeyUsageExtension]::new('DigitalSignature',$true))
        $codes = [OidCollection]::new()
        [void]$codes.Add([Oid]::new('1.3.6.1.5.5.7.3.3'))
        $request.CertificateExtensions.Add([X509EnhancedKeyUsageExtension]::new($codes,$true))
        $now = [DateTimeOffset]::UtcNow
        $cert = $request.CreateSelfSigned($now.AddHours(-1),$now.AddDays(1))
        $content = [ContentInfo]::new([Oid]::new('1.3.6.1.4.1.311.10.1'),[byte[]](48,3,2,1,1))
        $cms = [SignedCms]::new($content)
        $signer = [CmsSigner]::new($cert)
        $signer.IncludeOption = 'EndCertOnly'
        $cms.ComputeSignature($signer,$true)
        [Convert]::ToBase64String($cert.RawData)
        [Convert]::ToBase64String($cms.Encode())
    } finally {
        if ($cert) { $cert.Dispose() }
        $key.Dispose()
    }
}

function Invoke-TestSigner { $script:LASTEXITCODE = 0; $script:payload }
function Test-Path($LiteralPath) {
    if ($LiteralPath -eq $expectedRecord) { return $script:registered }
    if ($LiteralPath -eq $catPath) { return $null -ne $script:cat }
    # The Windows PowerShell provider can keep the empty view from before import.
    return $false
}
function Get-Item($LiteralPath, [switch]$Force) {
    if ($LiteralPath -eq $expectedRecord) { return @{ Property=@($ledger.Keys); ValueCount=$ledger.Count; SubKeyCount=0 } }
    return @{ PSIsContainer=($LiteralPath -eq $root); Attributes=if ($LiteralPath -eq $link) {1024} else {0} }
}
function Get-Acl($LiteralPath, $Path) {
    if ($LiteralPath -eq $expectedRecord) { throw 'Unsupported registry ACL lookup on Windows PowerShell 5.1' }
    $owner = [Security.Principal.SecurityIdentifier]::new('S-1-5-32-544')
    $everyone = [Security.Principal.SecurityIdentifier]::new('S-1-1-0')
    if ($Path -eq $expectedRecord) {
        $acl = [Security.AccessControl.RegistrySecurity]::new()
        $acl.AddAccessRule([Security.AccessControl.RegistryAccessRule]::new($everyone,'ReadKey','Allow'))
    } else {
        $acl = [Security.AccessControl.DirectorySecurity]::new()
        if ($LiteralPath -eq $writable) { $acl.AddAccessRule([Security.AccessControl.FileSystemAccessRule]::new($everyone,'Write','Allow')) }
    }
    $acl.SetOwner($owner)
    return $acl
}
function New-Item($Path) {
    if ($Path -ne $expectedRecord) { throw 'Unexpected certificate record' }
    $script:registered = $true
}
function New-ItemProperty($LiteralPath,$Name,$Value,$PropertyType) { $script:ledger.Add($Name,$Value) }
function Get-ItemPropertyValue($LiteralPath,$Name) { $ledger[$Name] }
function Remove-ItemProperty($LiteralPath,$Name) { $script:ledger.Remove($Name) }
function Remove-Item($LiteralPath, [switch]$Confirm) {
    if ($LiteralPath -eq $catPath) { $script:cat = $null }
    elseif ($LiteralPath -eq $expectedRecord) { $script:registered = $false }
    else { throw "Unexpected removal $LiteralPath" }
}
function Assert-Refused([scriptblock]$Action, $Expected) {
    try { & $Action }
    catch { if ($_.Exception.Message -notlike $Expected) { throw }; return }
    throw "Expected refusal $Expected"
}

$root = "Test:\Kivovik$Kind"
$catPath = "$root\Kivovik$Kind.cat"
$ledger = @{}
$certs = @{}
$one = New-TestSignature
$two = New-TestSignature
$payload = $one
Assert-Refused { Install-VirtualDriverTrust $Kind 'Test:\Elsewhere' } '*临时目录*'
$link = $root
Assert-Refused { Install-VirtualDriverTrust $Kind $root } '*路径无效*'
$link = $null
$writable = "$root\Kivovik${Kind}Sign.exe"
Assert-Refused { Install-VirtualDriverTrust $Kind $root } '*非管理员*'
$writable = $null
$otherSubject = if ($Kind -eq 'Hid') { 'Display' } else { 'HID' }
$payload = New-TestSignature -Label $otherSubject
Assert-Refused { Install-VirtualDriverTrust $Kind $root } '*用途无效*'
$payload = New-TestSignature -Ca
Assert-Refused { Install-VirtualDriverTrust $Kind $root } '*用途无效*'
$payload = $two[0],$one[1]
Assert-Refused { Install-VirtualDriverTrust $Kind $root } '*证书不一致*'
$broken = [Convert]::FromBase64String($one[1])
$broken[-1] = $broken[-1] -bxor 1
$payload = $one[0],[Convert]::ToBase64String($broken)
Assert-Refused { Install-VirtualDriverTrust $Kind $root } '*CheckSignature*'
if ($certs.Count -or $ledger.Count -or $cat) { throw 'Invalid inputs changed trust' }

$payload = $one
$foreign = Read-VirtualDriverCertificate $Kind $one[0]
$existing = "Cert:\LocalMachine\TrustedPublisher\$($foreign.Thumbprint)"
$certs[$existing] = $foreign
Assert-Refused { Install-VirtualDriverTrust $Kind $root } '*已存在*'
Remove-VirtualDriverTrust $Kind
if ($ledger.Count -or $registered -or $certs.Count -ne 1 -or !$certs.ContainsKey($existing)) { throw 'Claimed an external certificate' }
$certs.Remove($existing)
$foreign.Dispose()
$failStore = 'TrustedPublisher'
Assert-Refused { Install-VirtualDriverTrust $Kind $root } '*Insertion failed*'
if ($certs.Count -or $ledger.Count -or $registered -or $cat) { throw 'Failed to clean partial installation' }
$failStore = ''
$ignoreAdd = 'TrustedPublisher'
Assert-Refused { Install-VirtualDriverTrust $Kind $root } '*未能确认*'
if ($certs.Count -or $ledger.Count -or $registered -or $cat) { throw 'Silent insertion failure leaked trust' }
$ignoreAdd = ''
$first = Install-VirtualDriverTrust $Kind $root
if ($first -cne $one[0] -or $certs.Count -ne 2 -or [Convert]::ToBase64String($cat.ToArray()) -cne $one[1]) {
    throw 'Incorrect first installation'
}
Assert-Refused { Install-VirtualDriverTrust $Kind $root } '*已存在*'
if ($ledger.Count -ne 1 -or $certs.Count -ne 2) { throw 'Pre-existing certificate was changed' }
$changedPublisher = $existing
foreach ($changedField in 'HasPrivateKey','RawData') {
    $changedValue = if ($changedField -eq 'HasPrivateKey') { $true } else { [Convert]::FromBase64String($two[0]) }
    Assert-Refused { Remove-VirtualDriverTrust $Kind } '*归属已改变*'
    if ($ledger.Count -ne 1 -or $certs.Count -ne 2) { throw 'Changed certificate was removed' }
}
$changedPublisher = ''
$ignoreRemoval = $existing
Assert-Refused { Remove-VirtualDriverTrust $Kind -Certificate $first } '*未能移除*'
if ($ledger.Count -ne 1 -or $certs.Count -ne 1 -or !$certs.ContainsKey($existing)) {
    throw 'A remaining publisher lost its cleanup record'
}
$ignoreRemoval = ''
Remove-VirtualDriverTrust $Kind
if ($ledger.Count -or $certs.Count -or $registered) { throw 'Publisher cleanup retry failed' }
$first = Install-VirtualDriverTrust $Kind $root
$payload = $two
$second = Install-VirtualDriverTrust $Kind $root
if ($ledger.Count -ne 2 -or $certs.Count -ne 4) { throw 'Missing upgrade certificates' }
Remove-VirtualDriverTrust $Kind -Certificate $second
Remove-VirtualDriverTrust $Kind -Certificate $second
if ($ledger.Count -ne 1 -or $certs.Count -ne 2) { throw 'Removed an earlier certificate with the same subject' }

$id = @($ledger.Keys)[0]
$ledger[$id] = $second
Assert-Refused { Remove-VirtualDriverTrust $Kind } '*证书记录与证书不一致*'
$ledger[$id] = $first
$unrelated = Read-VirtualDriverCertificate $Kind $second
$certs["Cert:\LocalMachine\Root\$($unrelated.Thumbprint)"] = $unrelated
$failRemoval = "Cert:\LocalMachine\Root\$id"
Assert-Refused { Remove-VirtualDriverTrust $Kind } '*Removal failed*'
if ($ledger.Count -ne 1 -or $certs.Count -ne 2) { throw 'Interrupted cleanup lost ownership' }
$failRemoval = ''
$ignoreRemoval = "Cert:\LocalMachine\Root\$id"
Assert-Refused { Remove-VirtualDriverTrust $Kind } '*未能移除*'
if ($ledger.Count -ne 1 -or $certs.Count -ne 2 -or !$registered) { throw 'Silent removal failure lost ownership' }
$ignoreRemoval = ''
Remove-VirtualDriverTrust $Kind
Remove-VirtualDriverTrust $Kind
Remove-VirtualDriverCatalog $Kind $root
if ($certs.Count -ne 1 -or $registered -or $ledger.Count -or $cat -or !$certs.ContainsValue($unrelated)) {
    throw 'Did not preserve unrelated certificate on uninstall'
}
$unrelated.Dispose()
Write-Output "Virtual $Kind trust tests passed."
