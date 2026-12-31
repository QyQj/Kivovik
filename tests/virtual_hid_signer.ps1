# Run with the corresponding driver build output. No elevation or trust changes.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$Build, [ValidateSet('Hid','Display')][string]$Kind = 'Hid')
$ErrorActionPreference = 'Stop'
$subject = if ($Kind -eq 'Hid') { 'HID' } else { 'Display' }
Add-Type -AssemblyName System.Security
$buildDir = (Resolve-Path -LiteralPath $Build).Path
$package = Join-Path $buildDir 'package'
$original = [Security.Cryptography.Pkcs.SignedCms]::new()
$original.Decode([IO.File]::ReadAllBytes("$package\Kivovik$Kind.cat"))
if ($original.SignerInfos.Count -or $original.ContentInfo.ContentType.Value -ne '1.3.6.1.4.1.311.10.1') {
    throw 'Expected an unsigned WDK catalog.'
}

$test = (New-Item -ItemType Directory -Path "$buildDir\signer $([Guid]::NewGuid().ToString('N'))").FullName
$signer = "$test\Kivovik${Kind}Sign.exe"
$inf = "$test\Kivovik$Kind.inf"
$dll = "$test\Kivovik$Kind.dll"

function Confirm-Rejected {
    $ErrorActionPreference = 'Continue'
    $result = @(& $signer @args 2>$null)
    if ($LASTEXITCODE -eq 0 -or $result.Count) { throw 'Unexpected output for an invalid package or command.' }
}

function Get-SigningIdentity {
    $result = @(& $signer)
    if ($LASTEXITCODE -or $result.Count -ne 2) { throw 'Local signing failed.' }
    $cms = [Security.Cryptography.Pkcs.SignedCms]::new()
    $cms.Decode([Convert]::FromBase64String($result[1]))
    $cms.CheckSignature($true)
    if ($cms.SignerInfos.Count -ne 1 -or $cms.Certificates.Count -ne 1 -or
        $cms.ContentInfo.ContentType.Value -ne $original.ContentInfo.ContentType.Value -or
        [Convert]::ToBase64String($cms.ContentInfo.Content) -cne [Convert]::ToBase64String($original.ContentInfo.Content)) {
        throw 'Unexpected signed catalog contents.'
    }
    $cert = $cms.SignerInfos[0].Certificate
    if (!$cert -or $cert.HasPrivateKey -or [Convert]::ToBase64String($cert.RawData) -cne $result[0] -or
        $cert.Subject -cne $cert.Issuer -or $cert.Subject -cnotmatch "^CN=Kivovik Local $subject [a-f0-9]{32}$" -or
        $cert.NotBefore -gt [DateTime]::Now -or $cert.NotAfter -le [DateTime]::Now) {
        throw 'Expected only the one-time public certificate.'
    }
    $eku = $cert.Extensions['2.5.29.37']
    $constraint = $cert.Extensions['2.5.29.19']
    if (!$constraint -or $constraint.CertificateAuthority -or
        $cert.Extensions['2.5.29.15'].KeyUsages -ne 'DigitalSignature' -or
        $eku.EnhancedKeyUsages.Count -ne 1 -or $eku.EnhancedKeyUsages[0].Value -ne '1.3.6.1.5.5.7.3.3') {
        throw 'The generated certificate must only allow code signing.'
    }
    foreach ($store in 'CurrentUser\My','LocalMachine\My','LocalMachine\Root','LocalMachine\TrustedPublisher') {
        if (Test-Path -LiteralPath "Cert:\$store\$($cert.Thumbprint)") {
            throw 'The signing program unexpectedly persisted a certificate.'
        }
    }
    return $cert
}

try {
    Copy-Item -LiteralPath "$buildDir\Kivovik${Kind}Sign.exe" -Destination $signer
    Copy-Item -LiteralPath "$package\Kivovik$Kind.dll" -Destination $dll
    Confirm-Rejected
    Copy-Item -LiteralPath "$package\Kivovik$Kind.inf" -Destination $inf
    Confirm-Rejected "$package\Kivovik$Kind.cat"
    $first = Get-SigningIdentity
    $second = Get-SigningIdentity
    if ($first.Subject -eq $second.Subject -or $first.GetPublicKeyString() -eq $second.GetPublicKeyString()) {
        throw 'Two invocations reused a signing identity.'
    }
    foreach ($file in $inf, $dll) {
        $contents = [IO.File]::ReadAllBytes($file)
        $contents[0] = $contents[0] -bxor 1
        [IO.File]::WriteAllBytes($file, $contents)
        Confirm-Rejected
        Copy-Item -LiteralPath "$package\$([IO.Path]::GetFileName($file))" -Destination $file -Force
    }
    if (@(Get-ChildItem -LiteralPath $test -Force).Count -ne 3) { throw 'Unexpected output in the staging directory.' }
    Write-Output "Local $Kind signer tests passed."
} finally {
    foreach ($file in $signer, $inf, $dll) {
        if (Test-Path -LiteralPath $file -PathType Leaf) { Remove-Item -LiteralPath $file }
    }
    [IO.Directory]::Delete($test, $false)
}
