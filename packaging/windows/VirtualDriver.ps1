#Requires -RunAsAdministrator
function Get-VirtualDriverInfo([Parameter(Mandatory)][ValidateSet('Hid','Display')][string]$Kind) {
    $display = $Kind -eq 'Display'
    [pscustomobject]@{
        Name = "Kivovik$Kind"
        Hardware = "ROOT\Kivovik$Kind"
        Record = "HKLM:\SOFTWARE\Kivovik.Virtual$Kind"
        ClassName = if ($display) { 'Display' } else { 'HIDClass' }
        ClassId = if ($display) { [guid]'4D36E968-E325-11CE-BFC1-08002BE10318' } else { [guid]'745A17A0-74D3-11D0-B6FE-00A0C90F57DA' }
    }
}

function Initialize-VirtualDriverApi {
    if (![Environment]::Is64BitProcess) { throw '请使用 64 位 Windows PowerShell 安装虚拟设备。' }
    if ('KivovikDriverDevice' -as [type]) { return }
    Add-Type -TypeDefinition @'
using System;
using System.ComponentModel;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32.SafeHandles;

[assembly: DefaultDllImportSearchPaths(DllImportSearchPath.System32)]
public sealed class KivovikDriverDevice : SafeHandleZeroOrMinusOneIsInvalid {
    private KivovikDriverDevice() : base(true) {}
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
    static extern KivovikDriverDevice SetupDiCreateDeviceInfoList(IntPtr deviceClass, IntPtr window);
    [DllImport("setupapi.dll", ExactSpelling=true)]
    static extern int SetupDiDestroyDeviceInfoList(IntPtr list);
    [DllImport("setupapi.dll", CharSet=CharSet.Unicode, ExactSpelling=true, SetLastError=true)]
    static extern int SetupDiCreateDeviceInfoW(KivovikDriverDevice list, string instance, ref Guid deviceClass,
        string description, IntPtr window, uint flags, ref Device node);
    [DllImport("setupapi.dll", CharSet=CharSet.Unicode, ExactSpelling=true, SetLastError=true)]
    static extern int SetupDiSetDeviceRegistryPropertyW(KivovikDriverDevice list, ref Device node,
        uint property, byte[] value, uint length);
    [DllImport("setupapi.dll", ExactSpelling=true, SetLastError=true)]
    static extern int SetupDiRegisterDeviceInfo(KivovikDriverDevice list, ref Device node, uint flags,
        IntPtr compare, IntPtr context, IntPtr duplicate);
    [DllImport("setupapi.dll", CharSet=CharSet.Unicode, ExactSpelling=true, SetLastError=true)]
    static extern int SetupDiOpenDeviceInfoW(KivovikDriverDevice list, string instance, IntPtr window,
        uint flags, ref Device node);
    [DllImport("newdev.dll", ExactSpelling=true, SetLastError=true)]
    static extern int DiInstallDevice(IntPtr window, KivovikDriverDevice list, ref Device node,
        IntPtr driver, uint flags, out int restart);
    [DllImport("newdev.dll", ExactSpelling=true, SetLastError=true)]
    static extern int DiUninstallDevice(IntPtr window, KivovikDriverDevice list, ref Device node,
        uint flags, out int restart);

    public static bool Trusted(string inf, bool trustedPublisher) {
        var signer = new Signer { Size = (uint)Marshal.SizeOf(typeof(Signer)) };
        int ok = SetupVerifyInfFileW(inf, IntPtr.Zero, ref signer);
        // Windows reports a trusted Authenticode publisher as ERROR_AUTHENTICODE_TRUSTED_PUBLISHER.
        int error = ok == 0 ? Marshal.GetLastWin32Error() : 0;
        bool verified = ok != 0 || (error == unchecked((int)0xe0000241) && trustedPublisher);
        if (verified && String.Equals(Path.GetFileName(signer.Catalog), Path.ChangeExtension(Path.GetFileName(inf), ".cat"), StringComparison.OrdinalIgnoreCase))
            return true;
        Console.WriteLine("SetupAPI 验证虚拟设备 INF 失败，返回码 0x{0:X8}，发布者受信任：{1}。",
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
    public static bool Configure(string instance, string hardware, Guid deviceClass, bool create, bool remove) {
        var none = IntPtr.Zero;
        using (var list = SetupDiCreateDeviceInfoList(none, none)) {
            if (list.IsInvalid) throw new Win32Exception(Marshal.GetLastWin32Error());
            var node = new Device { Size = (uint)Marshal.SizeOf(typeof(Device)) };
            if (create) {
                Check(SetupDiCreateDeviceInfoW(list, instance, ref deviceClass, null, none, 0, ref node));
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

function Read-VirtualDriverManifestVersion($driver, [string]$Source, [string]$Companion) {
    $folder = Get-Item -LiteralPath $Source -Force
    if (!$folder.PSIsContainer -or ($folder.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
        throw '虚拟设备驱动目录无效。'
    }
    foreach ($name in "$($driver.Name).inf","$($driver.Name).dll",$Companion) {
        $file = Get-Item -LiteralPath "$Source\$name" -Force
        if ($file.PSIsContainer -or ($file.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
            throw "虚拟设备驱动文件无效。$name"
        }
    }
    $inf = "$Source\$($driver.Name).inf"
    $contents = Get-Content -LiteralPath $inf -Raw
    $hardware = [regex]::Escape($driver.Hardware)
    if ($contents -notmatch "(?m)^Class\s*=\s*$($driver.ClassName)\s*$" -or
        $contents -notmatch "(?m)^ClassGuid\s*=\s*\{$($driver.ClassId)\}\s*$" -or
        $contents -notmatch '(?m)^Provider\s*=\s*"Kivovik"\s*$' -or
        $contents -notmatch "(?m)^\[Devices\.NTamd64(?:\.[0-9.]+)?\]\s*%Device%\s*=\s*\w+,\s*$hardware\s*$" -or
        $contents -notmatch "(?m)^CatalogFile\s*=\s*$($driver.Name)\.cat\s*$" -or
        $contents -notmatch '(?m)^DriverVer\s*=\s*[0-9/]+,\s*(\d+\.\d+\.\d+\.\d+)\s*$') {
        throw "无法识别 $($driver.Name) 驱动版本或签名目录。"
    }
    return [version]$Matches[1]
}

function Get-VirtualDriverVersion($driver, [string]$Source, [string]$Certificate, [string]$Published) {
    $version = Read-VirtualDriverManifestVersion $driver $Source "$($driver.Name).cat"
    $signature = Get-AuthenticodeSignature -LiteralPath "$Source\$($driver.Name).cat"
    if ($signature.Status -ne 'Valid' -or !$signature.SignerCertificate) {
        if ($Published) {
            throw "Windows 未能验证 $($driver.Name) 驱动包 $Published 的目录签名。若这是卸载时保留的自签包，请让管理员核对归属，确认没有设备使用后移除该包，再重新安装。"
        }
        throw '虚拟设备驱动包缺少有效的 Windows 目录签名。'
    }
    if ($Certificate -and [Convert]::ToBase64String($signature.SignerCertificate.RawData) -cne $Certificate) {
        throw '虚拟设备目录签名证书与本次创建的证书不符。'
    }
    $trusted = Invoke-VirtualDriverCertificateStore Contains TrustedPublisher $signature.SignerCertificate
    if (![KivovikDriverDevice]::Trusted("$Source\$($driver.Name).inf", [bool]$trusted)) {
        throw '虚拟设备 INF 签名无效或发布者未受信任。'
    }
    return $version
}

function Get-VirtualDriverPackages($driver) {
    Get-WindowsDriver -Online | Where-Object {
        $_.OriginalFileName -like "*\$($driver.Name).inf" -and $_.ProviderName -eq 'Kivovik' -and
        $_.Driver -match '^oem\d+\.inf$' -and $_.ClassName -eq $driver.ClassName
    } | Sort-Object { [version]$_.Version } -Descending
}

function Get-VirtualDriverDevices($driver) {
    Get-PnpDevice | Where-Object { $_.HardwareID -contains $driver.Hardware -or $_.CompatibleID -contains $driver.Hardware }
}

function Get-VirtualDriverBinding([string]$Instance) {
    # WMI may retain an old instance, omit a new one, or mark a trusted local catalog unsigned.
    $properties = Get-PnpDeviceProperty -InstanceId $Instance -KeyName 'DEVPKEY_Device_DriverInfPath','DEVPKEY_Device_DriverVersion'
    $inf = $properties | Where-Object KeyName -eq 'DEVPKEY_Device_DriverInfPath'
    $version = $properties | Where-Object KeyName -eq 'DEVPKEY_Device_DriverVersion'
    # An interrupted registration can have no binding. Conflicting identities are never an unbound device.
    if (!$properties) { return }
    if (@($inf).Count -ne 1 -or $inf.InstanceId -ne $Instance -or @($version).Count -gt 1 -or
        ($version -and $version.InstanceId -ne $Instance)) {
        throw '无法确认虚拟设备的驱动绑定信息，请检查设备实例后重试。'
    }
    [pscustomobject]@{
        DeviceID = $inf.InstanceId
        InfName = $inf.Data
        DriverVersion = $version.Data
    }
}

function Test-VirtualDriverBinding($driver, $Device, $Binding, $Package) {
    return $Device.Status -eq 'OK' -and $Device.HardwareID -contains $driver.Hardware -and
        $Binding -and $Binding.DeviceID -eq $Device.InstanceId -and
        $Binding.InfName -eq $Package.Driver -and $Binding.DriverVersion -eq "$($Package.Version)"
}

function Assert-VirtualDriverPackage($driver, $Package, [string]$Certificate) {
    $stored = Get-VirtualDriverVersion $driver (Split-Path -Parent $Package.OriginalFileName) $Certificate $Package.Driver
    if ($stored -ne [version]$Package.Version) { throw '驱动程序存储中的虚拟设备版本不一致。' }
}

function Get-VirtualDriverRecord($driver) {
    if (Test-Path $driver.Record) {
        $saved = (Get-ItemProperty $driver.Record).State
        if (!$saved) { return }
        $state = ConvertFrom-Json $saved
        $instancePattern = '^' + [regex]::Escape($driver.Hardware) + '\\[a-f\d]{32}$'
        if ($state.Instance -notmatch $instancePattern -or !$state.Packages) {
            throw '虚拟设备安装记录不完整，未改动现有设备。'
        }
        return $state
    }
}

function Find-VirtualDriverPackage($Packages, $Entry) {
    $Packages | Where-Object {
        $_.Driver -eq $Entry.Published -and $_.OriginalFileName -eq $Entry.Original -and
        [version]$_.Version -eq [version]$Entry.Version
    }
}

function Install-VirtualDriver(
    [Parameter(Mandatory)][ValidateSet('Hid','Display')][string]$Kind,
    [Parameter(Mandatory)][string]$Source,
    [switch]$LocalSign,
    [switch]$ManagedOnly) {
    $ErrorActionPreference = 'Stop'
    $driver = Get-VirtualDriverInfo $Kind
    $state = Get-VirtualDriverRecord $driver
    if ($ManagedOnly -and !$state) { throw '未找到虚拟设备安装记录，已跳过自动升级。' }
    Initialize-VirtualDriverApi
    # The unsigned INF only guides version selection. Verify a signed package before using it.
    $version = if ($LocalSign) { Read-VirtualDriverManifestVersion $driver $Source "$($driver.Name)Sign.exe" }
    else { Get-VirtualDriverVersion $driver $Source }
    $packages = @(Get-VirtualDriverPackages $driver)
    $devices = @(Get-VirtualDriverDevices $driver)
    if ($devices.Count -gt 1 -or ($devices.Count -and $devices[0].HardwareID -notcontains $driver.Hardware)) {
        throw '已有其他匹配的虚拟设备，未创建或更换设备。'
    }
    if ($devices.Count) {
        $node = $devices[0]
        $binding = Get-VirtualDriverBinding $node.InstanceId
        $current = $packages | Where-Object Driver -eq $binding.InfName
        $owned = $state -and $node.InstanceId -eq $state.Instance -and
            (!$binding.InfName -or ($state.Packages | Where-Object { Find-VirtualDriverPackage $current $_ }))
        # Only an explicit installation may reuse an externally managed device.
        if (($owned -or !$ManagedOnly) -and $current -and [version]$current.Version -ge $version -and
            (Test-VirtualDriverBinding $driver $node $binding $current)) {
            Assert-VirtualDriverPackage $driver $current
            return
        }
        if (!$owned) { throw '虚拟设备或驱动已由外部管理，未覆盖原设备。' }
    }

    $target = $packages | Where-Object { [version]$_.Version -ge $version } | Select-Object -First 1
    $added = $false
    if (!$target) {
        $certificate = $null
        try {
            if ($LocalSign) {
                $certificate = Install-VirtualDriverTrust -Kind $Kind -Source $Source
                if (!$certificate -or (Get-VirtualDriverVersion $driver $Source $certificate) -ne $version) {
                    throw '本机签名后的虚拟设备驱动版本不一致。'
                }
            }
            $published = [KivovikDriverDevice]::Stage("$Source\$($driver.Name).inf", [ref]$added)
        } finally {
            # Another installer may have staged the same driver during signing.
            if ($certificate -and !$added) { Remove-VirtualDriverTrust -Kind $Kind -Certificate $certificate }
        }
        $target = Get-VirtualDriverPackages $driver | Where-Object { $_.Driver -eq $published -and [version]$_.Version -eq $version }
        if (@($target).Count -ne 1 -or !$target) { throw '无法确认 Windows 暂存的虚拟设备驱动包。' }
    }
    if (!$added) { Assert-VirtualDriverPackage $driver $target }
    if (!$state) {
        $state = [pscustomobject]@{ Instance = "$($driver.Hardware)\$([Guid]::NewGuid().ToString('N'))"; Packages = @() }
    }
    if (!($state.Packages | Where-Object { Find-VirtualDriverPackage $target $_ })) {
        $state.Packages += [pscustomobject]@{
            Published = $target.Driver
            Original = $target.OriginalFileName
            Version = "$($target.Version)"
            Added = $added
        }
    }
    # Remember the exact instance and package before binding, so an interrupted install can be retried.
    if (!(Test-Path $driver.Record)) { New-Item $driver.Record | Out-Null }
    Set-ItemProperty $driver.Record State ($state | ConvertTo-Json -Compress -Depth 3)
    # Keep ownership for cleanup if the newly published package fails verification.
    if ($added) { Assert-VirtualDriverPackage $driver $target $certificate }
    if ([KivovikDriverDevice]::Configure($state.Instance, $driver.Hardware, $driver.ClassId, !$devices.Count, $false)) {
        # The device is registered. Let setup finish installing the local relay before restart.
        Write-Output "Virtual${Kind}Restart"
        return
    }
    # PnP may publish the signed driver binding after the device has been started.
    for ($attempt = 0; $attempt -lt 6; ++$attempt) {
        if ($attempt) { Start-Sleep -Milliseconds 250 }
        $installed = @(Get-VirtualDriverDevices $driver)
        if ($installed.Count -ne 1 -or $installed[0].InstanceId -ne $state.Instance) { continue }
        $bound = Get-VirtualDriverBinding $state.Instance
        if (Test-VirtualDriverBinding $driver $installed[0] $bound $target) { return }
    }
    throw 'Windows 未能启动所选的虚拟设备驱动。'
}

function Remove-VirtualDriver(
    [Parameter(Mandatory)][ValidateSet('Hid','Display')][string]$Kind,
    [switch]$KeepPackage) {
    $ErrorActionPreference = 'Stop'
    $driver = Get-VirtualDriverInfo $Kind
    $state = Get-VirtualDriverRecord $driver
    # A failed installation may have recorded certificates before registering the device.
    if (!$state) { return Remove-VirtualDriverTrust -Kind $Kind }
    Initialize-VirtualDriverApi
    $devices = @(Get-VirtualDriverDevices $driver)
    $owned = $devices | Where-Object InstanceId -eq $state.Instance
    $packages = @(Get-VirtualDriverPackages $driver)
    if ($owned) {
        $binding = Get-VirtualDriverBinding $state.Instance
        $current = $packages | Where-Object Driver -eq $binding.InfName
        if ($owned.HardwareID -notcontains $driver.Hardware -or
            ($binding.InfName -and !($state.Packages | Where-Object { Find-VirtualDriverPackage $current $_ }))) {
            Write-Output "Virtual${Kind}Shared"
            return Remove-VirtualDriverTrust -Kind $Kind
        }
        if ([KivovikDriverDevice]::Configure($state.Instance, $driver.Hardware, $driver.ClassId, $false, $true)) {
            Write-Output "Virtual${Kind}Restart"
            $KeepPackage = $true
        }
    }
    if (!$KeepPackage) {
        $others = $devices | Where-Object InstanceId -ne $state.Instance
        # WMI can retain our own binding after DiUninstallDevice completes.
        $bindings = Get-CimInstance Win32_PnPSignedDriver | Where-Object DeviceID -ne $state.Instance
        foreach ($entry in $state.Packages) {
            if ($entry.Added -ne $true) { continue }
            $package = Find-VirtualDriverPackage $packages $entry
            if (!$package) { continue }
            if ($others -or ($bindings | Where-Object InfName -eq $package.Driver)) {
                Write-Output "Virtual${Kind}Shared"
                continue
            }
            # Never force removal, even if another device acquires the package after enumeration.
            & "$env:SystemRoot\System32\pnputil.exe" /delete-driver $package.Driver
            if ($LASTEXITCODE -eq 3010) { Write-Output "Virtual${Kind}Restart" }
            elseif ($LASTEXITCODE) { throw "Windows 未能移除虚拟设备驱动包。($LASTEXITCODE)" }
        }
    }
    Remove-VirtualDriverTrust -Kind $Kind
    Remove-Item $driver.Record
}
