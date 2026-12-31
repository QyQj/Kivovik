using namespace System.Security.Cryptography.X509Certificates
using namespace System.Security.Cryptography.Pkcs

function Assert-VirtualDriverProtection([string]$Path, [switch]$Directory, [switch]$Registry) {
    $administrators = 'S-1-5-18','S-1-5-32-544','S-1-5-80-956008885-3418522649-1831038044-1853292631-2271478464'
    if (!$Registry) {
        $item = Get-Item -LiteralPath $Path -Force
        if ($item.PSIsContainer -ne $Directory.IsPresent -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "虚拟设备签名路径无效。$Path"
        }
    }
    # Windows PowerShell 5.1 incorrectly resolves registry keys with Get-Acl -LiteralPath.
    $acl = if ($Registry) { Get-Acl -Path $Path } else { Get-Acl -LiteralPath $Path }
    if ($acl.GetOwner([Security.Principal.SecurityIdentifier]).Value -notin $administrators) {
        throw "虚拟设备签名路径不属于管理员。$Path"
    }
    foreach ($rule in $acl.GetAccessRules($true,$true,[Security.Principal.SecurityIdentifier])) {
        if ($rule.AccessControlType -ne 'Allow' -or ($rule.PropagationFlags -band 2) -or
            $rule.IdentityReference.Value -in $administrators) { continue }
        $writable = if ($Registry) {
            $rule.RegistryRights -band [Security.AccessControl.RegistryRights]'SetValue, CreateSubKey, CreateLink, Delete, ChangePermissions, TakeOwnership'
        } else {
            $rule.FileSystemRights -band [Security.AccessControl.FileSystemRights]'Write, DeleteSubdirectoriesAndFiles, Delete, ChangePermissions, TakeOwnership'
        }
        if ($writable) { throw "虚拟设备签名路径允许非管理员写入。$Path" }
    }
}

function Remove-VirtualDriverCatalog(
    [Parameter(Mandatory)][ValidateSet('Hid','Display')][string]$Kind,
    [Parameter(Mandatory)][string]$Source) {
    $ErrorActionPreference = 'Stop'
    if (![string]::Equals($Source, "$PSScriptRoot\Kivovik$Kind", 'OrdinalIgnoreCase')) {
        throw '虚拟设备签名目录必须位于安装器的受保护临时目录。'
    }
    Assert-VirtualDriverProtection $Source -Directory
    $path = "$Source\Kivovik$Kind.cat"
    if (Test-Path -LiteralPath $path) {
        Assert-VirtualDriverProtection $path
        Remove-Item -LiteralPath $path
    }
}

function Read-VirtualDriverCertificate(
    [Parameter(Mandatory)][ValidateSet('Hid','Display')][string]$Kind,
    [string]$Encoded) {
    $subject = if ($Kind -eq 'Hid') { 'HID' } else { 'Display' }
    $bytes = [Convert]::FromBase64String($Encoded)
    if ([X509Certificate2]::GetCertContentType($bytes) -ne [X509ContentType]::Cert) {
        throw '虚拟设备签名仅接受公钥证书。'
    }
    $cert = [X509Certificate2]::new($bytes)
    $constraints = $cert.Extensions['2.5.29.19']
    $usage = $cert.Extensions['2.5.29.37'].EnhancedKeyUsages
    if ($cert.HasPrivateKey -or [Convert]::ToBase64String($cert.RawData) -cne $Encoded -or
        $cert.Subject -cnotmatch "\ACN=Kivovik Local $subject [a-fA-F0-9]{32}\z" -or $cert.Issuer -cne $cert.Subject -or
        !$constraints -or $constraints.CertificateAuthority -or $usage.Count -ne 1 -or
        $usage[0].Value -ne '1.3.6.1.5.5.7.3.3' -or $cert.Extensions['2.5.29.15'].KeyUsages -ne [X509KeyUsageFlags]::DigitalSignature) {
        $cert.Dispose()
        throw '虚拟设备本机签名证书的身份或用途无效。'
    }
    return $cert
}

# Windows PowerShell 5.1 can keep a stale certificate provider view across an import or removal.
function Invoke-VirtualDriverCertificateStore(
    [ValidateSet('Contains','Add','Remove')][string]$Operation,
    [ValidateSet('Root','TrustedPublisher')][string]$Name,
    [X509Certificate2]$Certificate) {
    $store = [X509Store]::new($Name, [StoreLocation]::LocalMachine)
    $entries = $null
    try {
        $mode = if ($Operation -eq 'Contains') { [OpenFlags]::ReadOnly } else { [OpenFlags]::ReadWrite }
        $store.Open($mode)
        $entries = $store.Certificates
        $installed = $null
        foreach ($entry in $entries) {
            if ($entry.Thumbprint -cne $Certificate.Thumbprint) { continue }
            if ($installed -or $entry.HasPrivateKey -or
                [Convert]::ToBase64String($entry.RawData) -cne [Convert]::ToBase64String($Certificate.RawData)) {
                throw "虚拟设备证书归属已改变，保留现有证书。$Name"
            }
            $installed = $entry
        }
        switch ($Operation) {
            'Contains' { return [bool]$installed }
            'Add' {
                if ($installed) { throw '虚拟设备签名证书已存在，未接管现有证书。' }
                $store.Add($Certificate)
            }
            'Remove' { if ($installed) { $store.Remove($installed) } }
        }
    } finally {
        foreach ($entry in $entries) { $entry.Dispose() }
        $store.Dispose()
    }
}

function Remove-VirtualDriverTrust(
    [Parameter(Mandatory)][ValidateSet('Hid','Display')][string]$Kind,
    [ValidateNotNullOrEmpty()][string]$Certificate) {
    $trustRecord = "HKLM:\SOFTWARE\Kivovik.Virtual${Kind}Trust"
    $ErrorActionPreference = 'Stop'
    if (!(Test-Path -LiteralPath $trustRecord)) { return }
    Assert-VirtualDriverProtection $trustRecord -Registry
    foreach ($id in (Get-Item -LiteralPath $trustRecord).Property) {
        if ($id -cnotmatch '\A[A-F0-9]{40}\z') { throw '虚拟设备证书记录无法识别。' }
        $encoded = Get-ItemPropertyValue -LiteralPath $trustRecord -Name $id
        if ($Certificate -and $Certificate -cne $encoded) { continue }
        $cert = Read-VirtualDriverCertificate $Kind $encoded
        try {
            if ($cert.Thumbprint -cne $id) { throw '虚拟设备证书记录与证书不一致。' }
            foreach ($name in 'TrustedPublisher','Root') {
                Invoke-VirtualDriverCertificateStore Remove $name $cert
            }
            foreach ($name in 'TrustedPublisher','Root') {
                if (Invoke-VirtualDriverCertificateStore Contains $name $cert) {
                    throw "未能移除虚拟设备签名证书，已保留清理记录。$name"
                }
            }
            Remove-ItemProperty -LiteralPath $trustRecord -Name $id
        } finally { $cert.Dispose() }
    }
    $record = Get-Item -LiteralPath $trustRecord
    if (!$record.ValueCount -and !$record.SubKeyCount) { Remove-Item -LiteralPath $trustRecord }
}

function Install-VirtualDriverTrust(
    [Parameter(Mandatory)][ValidateSet('Hid','Display')][string]$Kind,
    [Parameter(Mandatory)][string]$Source) {
    $trustRecord = "HKLM:\SOFTWARE\Kivovik.Virtual${Kind}Trust"
    $ErrorActionPreference = 'Stop'
    Remove-VirtualDriverCatalog -Kind $Kind -Source $Source
    foreach ($file in "Kivovik${Kind}Sign.exe","Kivovik$Kind.inf","Kivovik$Kind.dll") {
        Assert-VirtualDriverProtection "$Source\$file"
    }
    $output = @(& "$Source\Kivovik${Kind}Sign.exe")
    if ($LASTEXITCODE -ne 0 -or $output.Count -ne 2) { throw '虚拟设备本机签名失败。' }

    $encoded = $output[0]
    $cert = Read-VirtualDriverCertificate $Kind $encoded
    $recorded = $false
    try {
        $catalog = [Convert]::FromBase64String($output[1])
        if ($PSVersionTable.PSEdition -eq 'Desktop') { Add-Type -AssemblyName System.Security }
        $cms = [SignedCms]::new()
        $cms.Decode($catalog)
        if ($cms.ContentInfo.ContentType.Value -ne '1.3.6.1.4.1.311.10.1' -or $cms.SignerInfos.Count -ne 1 -or
            $cms.Certificates.Count -ne 1 -or [Convert]::ToBase64String($cms.SignerInfos[0].Certificate.RawData) -cne $encoded -or
            $cert.NotBefore -gt [DateTime]::Now -or $cert.NotAfter -le [DateTime]::Now) {
            throw '虚拟设备目录签名与本次证书不一致。'
        }
        # Verify the catalog before granting any machine trust. SetupAPI checks it again after import.
        $cms.CheckSignature($true)
        $stream = [IO.File]::Open("$Source\Kivovik$Kind.cat", 'CreateNew', 'Write', 'None')
        try { $stream.Write($catalog, 0, $catalog.Length) } finally { $stream.Dispose() }

        $id = $cert.Thumbprint
        foreach ($name in 'Root','TrustedPublisher') {
            if (Invoke-VirtualDriverCertificateStore Contains $name $cert) {
                throw '虚拟设备签名证书已存在，未接管现有证书。'
            }
        }
        if (!(Test-Path -LiteralPath $trustRecord)) { New-Item -Path $trustRecord | Out-Null }
        Assert-VirtualDriverProtection $trustRecord -Registry
        # Commit ownership before either insertion. An interrupted install can leave just one copy.
        New-ItemProperty -LiteralPath $trustRecord -Name $id -Value $encoded -PropertyType String | Out-Null
        $recorded = $true
        foreach ($name in 'Root','TrustedPublisher') {
            Invoke-VirtualDriverCertificateStore Add $name $cert
            if (!(Invoke-VirtualDriverCertificateStore Contains $name $cert)) {
                throw "未能确认虚拟设备签名证书已写入。$name"
            }
        }
        return $encoded
    } catch {
        try { if ($recorded) { Remove-VirtualDriverTrust -Kind $Kind -Certificate $encoded } }
        finally { Remove-VirtualDriverCatalog -Kind $Kind -Source $Source }
        throw
    } finally { $cert.Dispose() }
}
