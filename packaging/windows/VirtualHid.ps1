#Requires -RunAsAdministrator
$hidRecord = 'HKLM:\SOFTWARE\Kivovik.VirtualHid'
$hidHardware = 'ROOT\KivovikHid'

function Initialize-VirtualHidApi {
    if (![Environment]::Is64BitProcess) { throw '请使用 64 位 Windows PowerShell 安装虚拟键鼠。' }
    if ('KivovikHidDevice' -as [type]) { return }
    Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32.SafeHandles;

[assembly: DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
public sealed class KivovikHidDevice : SafeHandleZeroOrMinusOneIsInvalid {
    private KivovikHidDevice() : base(true) {}
    protected override bool ReleaseHandle() { return SetupDiDestroyDeviceInfoList(handle) != 0; }

    [StructLayout(LayoutKind.Sequential)]
    struct Device {
        public uint Size;
        public Guid Class;
        public uint DevInst;
        public UIntPtr Reserved;
    }
    [StructLayout(LayoutKind.Sequential, CharSet = CharSet.Unicode)]
    struct Signer {
        public uint Size;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 260)] public string Catalog;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 260)] public string Publisher;
        [MarshalAs(UnmanagedType.ByValTStr, SizeConst = 260)] public string Version;
        public uint Score;
    }

    [DllImport("setupapi.dll", CharSet=CharSet.Unicode, ExactSpelling=true, SetLastError=true)]
    static extern int SetupVerifyInfFileW(string inf, IntPtr platform, ref Signer signer);
    [DllImport("setupapi.dll", CharSet=CharSet.Unicode, ExactSpelling=true, SetLastError=true)]
    static extern int SetupCopyOEMInfW(string inf, string media, uint type, uint style,
        [Out] char[] dest, uint size, out uint required, IntPtr file);
    [DllImport("setupapi.dll", ExactSpelling=true, SetLastError=true)]
    static extern KivovikHidDevice SetupDiCreateDeviceInfoList(IntPtr deviceClass, IntPtr window);
    [DllImport("setupapi.dll", ExactSpelling=true)]
    static extern int SetupDiDestroyDeviceInfoList(IntPtr list);
    [DllImport("setupapi.dll", CharSet=CharSet.Unicode, ExactSpelling=true, SetLastError=true)]
    static extern int SetupDiCreateDeviceInfoW(KivovikHidDevice list, string instance, ref Guid deviceClass,
        string description, IntPtr window, uint flags, ref Device node);
    [DllImport("setupapi.dll", CharSet=CharSet.Unicode, ExactSpelling=true, SetLastError=true)]
    static extern int SetupDiSetDeviceRegistryPropertyW(KivovikHidDevice list, ref Device node,
        uint property, byte[] value, uint length);
    [DllImport("setupapi.dll", ExactSpelling=true, SetLastError=true)]
    static extern int SetupDiRegisterDeviceInfo(KivovikHidDevice list, ref Device node, uint flags,
        IntPtr compare, IntPtr context, IntPtr duplicate);
    [DllImport("setupapi.dll", CharSet=CharSet.Unicode, ExactSpelling=true, SetLastError=true)]
    static extern int SetupDiOpenDeviceInfoW(KivovikHidDevice list, string instance, IntPtr window,
        uint flags, ref Device node);
    [DllImport("newdev.dll", ExactSpelling=true, SetLastError=true)]
    static extern int DiInstallDevice(IntPtr window, KivovikHidDevice list, ref Device node,
        IntPtr driver, uint flags, out int restart);
    [DllImport("newdev.dll", ExactSpelling=true, SetLastError=true)]
    static extern int DiUninstallDevice(IntPtr window, KivovikHidDevice list, ref Device node,
        uint flags, out int restart);

    public static bool Trusted(string inf, bool trustedPublisher) {
        var signer = new Signer { Size = (uint)Marshal.SizeOf(typeof(Signer)) };
        int ok = SetupVerifyInfFileW(inf, IntPtr.Zero, ref signer);
        // Windows reports a trusted Authenticode publisher as ERROR_AUTHENTICODE_TRUSTED_PUBLISHER.
        int error = ok == 0 ? Marshal.GetLastWin32Error() : 0;
        bool verified = ok != 0 || (error == unchecked((int)0xe0000241) && trustedPublisher);
        if (verified && String.Equals(Path.GetFileName(signer.Catalog), "KivovikHid.cat", StringComparison.OrdinalIgnoreCase))
            return true;
        Console.WriteLine("SetupAPI 验证虚拟键鼠 INF 失败，返回码 0x{0:X8}，发布者受信任：{1}。",
            error, trustedPublisher ? "是" : "否");
        return false;
    }

    public static string Stage(string inf, out bool added) {
        var path = new char[260];
        uint required;
        // SPOST_PATH, SP_COPY_NOOVERWRITE. Windows returns the existing OEM name on ERROR_FILE_EXISTS.
        added = SetupCopyOEMInfW(inf, null, 1, 8, path, (uint)path.Length, out required, IntPtr.Zero) != 0;
        if (!added) {
            int error = Marshal.GetLastWin32Error();
            if (error != 80) throw new Win32Exception(error);
        }
        int length = Array.IndexOf(path, '\0');
        if (length <= 0) throw new InvalidDataException("无法获取驱动程序存储中的 INF 文件名。");
        return Path.GetFileName(new string(path, 0, length));
    }

    static void Check(int result) {
        if (result == 0) throw new Win32Exception(Marshal.GetLastWin32Error());
    }
    public static bool Configure(string instance, string hardware, bool create, bool remove) {
        var none = IntPtr.Zero;
        using (var list = SetupDiCreateDeviceInfoList(none, none)) {
            if (list.IsInvalid) throw new Win32Exception(Marshal.GetLastWin32Error());
            var node = new Device { Size = (uint)Marshal.SizeOf(typeof(Device)) };
            if (create) {
                var hid = new Guid("745A17A0-74D3-11D0-B6FE-00A0C90F57DA");
                Check(SetupDiCreateDeviceInfoW(list, instance, ref hid, null, none, 0, ref node));
                byte[] ids = Encoding.Unicode.GetBytes(hardware + "\0\0");
                Check(SetupDiSetDeviceRegistryPropertyW(list, ref node, 1, ids, (uint)ids.Length));
                Check(SetupDiRegisterDeviceInfo(list, ref node, 0, none, none, none));
            } else {
                Check(SetupDiOpenDeviceInfoW(list, instance, none, 0, ref node));
            }
            int restart;
            if (remove) Check(DiUninstallDevice(none, list, ref node, 0, out restart));
            else Check(DiInstallDevice(none, list, ref node, none, 0, out restart));
            return restart != 0;
        }
    }
}
'@
}

function Read-VirtualHidManifestVersion([string]$Source, [string]$Companion) {
    $folder = Get-Item -LiteralPath $Source -Force
    if (!$folder.PSIsContainer -or ($folder.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw '虚拟键鼠驱动目录无效。'
    }
    foreach ($name in 'KivovikHid.inf','KivovikHid.dll',$Companion) {
        $file = Get-Item -LiteralPath "$Source\$name" -Force
        if ($file.PSIsContainer -or ($file.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "虚拟键鼠驱动文件无效。$name"
        }
    }
    $inf = "$Source\KivovikHid.inf"
    $contents = Get-Content -LiteralPath $inf -Raw
    if ($contents -notmatch '(?m)^Class=HIDClass\s*$' -or
        $contents -notmatch '(?m)^Provider="Kivovik"\s*$' -or
        $contents -notmatch '(?m)^\[Devices\.NTamd64(?:\.[0-9.]+)?\]\s*%Device%=\w+,ROOT\\KivovikHid\s*$' -or
        $contents -notmatch '(?m)^CatalogFile=KivovikHid\.cat\s*$' -or
        $contents -notmatch '(?m)^DriverVer=[0-9/]+,(\d+\.\d+\.\d+\.\d+)\s*$') {
        throw '无法识别虚拟键鼠驱动版本或签名目录。'
    }
    return [version]$Matches[1]
}

function Get-VirtualHidVersion([string]$Source, [string]$Certificate) {
    $version = Read-VirtualHidManifestVersion $Source 'KivovikHid.cat'
    $signature = Get-AuthenticodeSignature -LiteralPath "$Source\KivovikHid.cat"
    if ($signature.Status -ne 'Valid' -or !$signature.SignerCertificate) {
        throw '虚拟键鼠驱动包缺少有效的 Windows 目录签名。'
    }
    if ($Certificate -and [Convert]::ToBase64String($signature.SignerCertificate.RawData) -cne $Certificate) {
        throw '虚拟键鼠目录签名证书与本次创建的证书不符。'
    }
    $trusted = Invoke-VirtualHidCertificateStore Contains TrustedPublisher $signature.SignerCertificate
    if (![KivovikHidDevice]::Trusted("$Source\KivovikHid.inf", [bool]$trusted)) {
        throw '虚拟键鼠 INF 签名无效或发布者未受信任。'
    }
    return $version
}

function Get-VirtualHidPackages {
    Get-WindowsDriver -Online | Where-Object {
        $_.OriginalFileName -like '*\KivovikHid.inf' -and $_.ProviderName -eq 'Kivovik' -and
        $_.Driver -match '^oem\d+\.inf$' -and $_.ClassName -eq 'HIDClass'
    } | Sort-Object { [version]$_.Version } -Descending
}

function Get-VirtualHidDevices {
    Get-PnpDevice | Where-Object { $_.HardwareID -contains $hidHardware -or $_.CompatibleID -contains $hidHardware }
}

function Get-VirtualHidBinding([string]$Instance) {
    # WMI may retain an old instance, omit a new one, or mark a trusted local catalog unsigned.
    $properties = Get-PnpDeviceProperty -InstanceId $Instance -KeyName 'DEVPKEY_Device_DriverInfPath','DEVPKEY_Device_DriverVersion'
    $inf = $properties | Where-Object KeyName -eq 'DEVPKEY_Device_DriverInfPath'
    $version = $properties | Where-Object KeyName -eq 'DEVPKEY_Device_DriverVersion'
    if (!$inf -or @($inf).Count -ne 1 -or $inf.InstanceId -ne $Instance) { return }
    [pscustomobject]@{
        DeviceID = $inf.InstanceId
        InfName = $inf.Data
        DriverVersion = if (@($version).Count -eq 1 -and $version.InstanceId -eq $Instance) { $version.Data }
    }
}

function Test-VirtualHidBinding($Device, $Binding, $Package) {
    return $Device.Status -eq 'OK' -and $Device.HardwareID -contains $hidHardware -and
        $Binding -and $Binding.DeviceID -eq $Device.InstanceId -and
        $Binding.InfName -eq $Package.Driver -and $Binding.DriverVersion -eq "$($Package.Version)"
}

function Assert-VirtualHidPackage($Package, [string]$Certificate) {
    $stored = Get-VirtualHidVersion (Split-Path -Parent $Package.OriginalFileName) $Certificate
    if ($stored -ne [version]$Package.Version) { throw '驱动程序存储中的虚拟键鼠版本不一致。' }
}

function Get-VirtualHidRecord {
    if (Test-Path $hidRecord) {
        $saved = (Get-ItemProperty $hidRecord).State
        if (!$saved) { return }
        $state = ConvertFrom-Json $saved
        if ($state.Instance -notmatch '^ROOT\\KivovikHid\\[a-f\d]{32}$' -or !$state.Packages) {
            throw '虚拟键鼠安装记录不完整，未改动现有设备。'
        }
        return $state
    }
}

function Find-VirtualHidPackage($Packages, $Entry) {
    $Packages | Where-Object {
        $_.Driver -eq $Entry.Published -and $_.OriginalFileName -eq $Entry.Original -and
        [version]$_.Version -eq [version]$Entry.Version
    }
}

function Install-VirtualHid([Parameter(Mandatory)][string]$Source, [switch]$LocalSign) {
    $ErrorActionPreference = 'Stop'
    Initialize-VirtualHidApi
    # The unsigned INF only guides version selection. Verify a signed package before using it.
    $version = if ($LocalSign) { Read-VirtualHidManifestVersion $Source 'KivovikHidSign.exe' }
    else { Get-VirtualHidVersion $Source }
    $state = Get-VirtualHidRecord
    $packages = @(Get-VirtualHidPackages)
    $devices = @(Get-VirtualHidDevices)
    if ($devices.Count -gt 1 -or ($devices.Count -and $devices[0].HardwareID -notcontains $hidHardware)) {
        throw '已有其他匹配的虚拟键鼠设备，未创建或更换设备。'
    }
    if ($devices.Count) {
        $node = $devices[0]
        $binding = Get-VirtualHidBinding $node.InstanceId
        $current = $packages | Where-Object Driver -eq $binding.InfName
        if ($current -and [version]$current.Version -ge $version -and (Test-VirtualHidBinding $node $binding $current)) {
            # Reuse an existing device only after checking its own package. Ownership stays unchanged.
            Assert-VirtualHidPackage $current
            return
        }
        if (!$state -or $node.InstanceId -ne $state.Instance -or
            ($binding.InfName -and !($state.Packages | Where-Object { Find-VirtualHidPackage $current $_ }))) {
            throw '虚拟键鼠设备或驱动已由外部管理，未覆盖原设备。'
        }
    }

    $target = $packages | Where-Object { [version]$_.Version -ge $version } | Select-Object -First 1
    $added = $false
    if (!$target) {
        $certificate = $null
        try {
            if ($LocalSign) {
                $certificate = Install-VirtualHidTrust -Source $Source
                if (!$certificate -or (Get-VirtualHidVersion $Source $certificate) -ne $version) {
                    throw '本机签名后的虚拟键鼠驱动版本不一致。'
                }
            }
            $published = [KivovikHidDevice]::Stage("$Source\KivovikHid.inf", [ref]$added)
        } finally {
            # Another installer may have staged the same driver during signing.
            if ($certificate -and !$added) { Remove-VirtualHidTrust -Certificate $certificate }
        }
        $target = Get-VirtualHidPackages | Where-Object { $_.Driver -eq $published -and [version]$_.Version -eq $version }
        if (@($target).Count -ne 1 -or !$target) { throw '无法确认 Windows 暂存的虚拟键鼠驱动包。' }
    }
    if (!$added) { Assert-VirtualHidPackage $target }
    if (!$state) {
        $state = [pscustomobject]@{ Instance = "$hidHardware\$([Guid]::NewGuid().ToString('N'))"; Packages = @() }
    }
    if (!($state.Packages | Where-Object { Find-VirtualHidPackage $target $_ })) {
        $state.Packages += [pscustomobject]@{
            Published = $target.Driver
            Original = $target.OriginalFileName
            Version = "$($target.Version)"
            Added = $added
        }
    }
    # Remember the exact instance and package before binding, so an interrupted install can be retried.
    if (!(Test-Path $hidRecord)) { New-Item $hidRecord | Out-Null }
    Set-ItemProperty $hidRecord State ($state | ConvertTo-Json -Compress -Depth 3)
    # Keep ownership for cleanup if the newly published package fails verification.
    if ($added) { Assert-VirtualHidPackage $target $certificate }
    if ([KivovikHidDevice]::Configure($state.Instance, $hidHardware, !$devices.Count, $false)) {
        # The device is registered. Let setup finish installing the local relay before restart.
        Write-Output 'VirtualHidRestart'
        return
    }
    # PnP may publish the signed driver binding after the device has been started.
    for ($attempt = 0; $attempt -lt 6; ++$attempt) {
        if ($attempt) { Start-Sleep -Milliseconds 250 }
        $installed = @(Get-VirtualHidDevices)
        if ($installed.Count -ne 1 -or $installed[0].InstanceId -ne $state.Instance) { continue }
        $bound = Get-VirtualHidBinding $state.Instance
        if (Test-VirtualHidBinding $installed[0] $bound $target) { return }
    }
    throw 'Windows 未能启动所选的虚拟键鼠驱动。'
}

function Remove-VirtualHid([switch]$KeepPackage) {
    $ErrorActionPreference = 'Stop'
    $state = Get-VirtualHidRecord
    # A failed installation may have recorded certificates before registering the device.
    if (!$state) { return Remove-VirtualHidTrust }
    Initialize-VirtualHidApi
    $devices = @(Get-VirtualHidDevices)
    $owned = $devices | Where-Object InstanceId -eq $state.Instance
    $packages = @(Get-VirtualHidPackages)
    if ($owned) {
        $binding = Get-VirtualHidBinding $state.Instance
        $current = $packages | Where-Object Driver -eq $binding.InfName
        if ($owned.HardwareID -notcontains $hidHardware -or
            ($binding.InfName -and !($state.Packages | Where-Object { Find-VirtualHidPackage $current $_ }))) {
            Write-Output 'VirtualHidShared'
            return Remove-VirtualHidTrust
        }
        if ([KivovikHidDevice]::Configure($state.Instance, $hidHardware, $false, $true)) {
            Write-Output 'VirtualHidRestart'
            $KeepPackage = $true
        }
    }
    if (!$KeepPackage) {
        $others = $devices | Where-Object InstanceId -ne $state.Instance
        # WMI can retain our own binding after DiUninstallDevice completes.
        $bindings = Get-CimInstance Win32_PnPSignedDriver | Where-Object DeviceID -ne $state.Instance
        foreach ($entry in $state.Packages) {
            if ($entry.Added -ne $true) { continue }
            $package = Find-VirtualHidPackage $packages $entry
            if (!$package) { continue }
            if ($others -or ($bindings | Where-Object InfName -eq $package.Driver)) {
                Write-Output 'VirtualHidShared'
                continue
            }
            # Never force removal, even if another device acquires the package after enumeration.
            & "$env:SystemRoot\System32\pnputil.exe" /delete-driver $package.Driver
            if ($LASTEXITCODE -eq 3010) { Write-Output 'VirtualHidRestart' }
            elseif ($LASTEXITCODE) { throw "Windows 未能移除虚拟键鼠驱动包。($LASTEXITCODE)" }
        }
    }
    Remove-VirtualHidTrust
    Remove-Item $hidRecord
}
