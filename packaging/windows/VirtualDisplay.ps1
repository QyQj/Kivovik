#Requires -RunAsAdministrator
$driverRecord = 'HKLM:\SOFTWARE\Kivovik.Setup'
$vendor = 'HKLM:\SOFTWARE\MikeTheTech'
$displayKey = "$vendor\VirtualDisplayDriver"
$displayRoot = "$env:ProgramFiles\Kivovik"
$displayPath = "$displayRoot\VirtualDisplay"

function Get-DisplayDriver {
    Get-WindowsDriver -Online | Where-Object { $_.OriginalFileName -like '*\MttVDD.inf' }
}
function Test-OtherDisplay([string]$Published) {
    if ($Published -and (Get-CimInstance Win32_PnPSignedDriver | Where-Object {
        $_.InfName -eq $Published -and $_.DeviceID -ne 'SWD\Kivovik\RemoteDisplay'
    })) { return $true }
    foreach ($device in Get-PnpDevice) {
        if ($device.InstanceId -eq 'SWD\Kivovik\RemoteDisplay') { continue }
        if ($device.HardwareID -match '^(ROOT\\)?MttVDD$' -or $device.CompatibleID -contains 'MttVDD') {
            return $true
        }
    }
    return $false
}
function Install-DisplayDriver([string]$Source) {
    if (Test-Path $driverRecord) { return }
    if ((Test-Path $displayKey) -or (Test-Path $displayPath) -or (Get-DisplayDriver) -or (Test-OtherDisplay)) {
        throw '检测到已有 MttVDD 驱动、配置或设备，已保留原状。请按 README 核对虚拟屏设置。'
    }
    if (Test-Path $displayRoot) { Assert-Directory $displayRoot }
    & "$env:SystemRoot\System32\pnputil.exe" /add-driver "$Source\MttVDD.inf"
    if ($LASTEXITCODE) { throw "Windows 未接受虚拟屏驱动。请检查驱动签名和发布者信任。($LASTEXITCODE)" }
    $drivers = @(Get-DisplayDriver | Where-Object { $_.ProviderName -eq 'MikeTheTech' -and $_.Version -eq '26.12.3.103' })
    if ($drivers.Count -ne 1 -or $drivers[0].Driver -notmatch '^oem\d+\.inf$') {
        throw '无法唯一确认新增的 MttVDD 驱动。请检查 Windows 驱动程序存储。'
    }
    $driver = $drivers[0]
    New-Item $driverRecord | Out-Null
    Set-ItemProperty $driverRecord Published $driver.Driver
    Set-ItemProperty $driverRecord Original $driver.OriginalFileName
    if (!(Test-Path $displayRoot)) {
        New-Item -Type Directory $displayRoot | Out-Null
        Set-ItemProperty $driverRecord CreatedRoot 1
    }
    New-Item -Type Directory $displayPath | Out-Null
    if (!(Test-Path $vendor)) {
        New-Item $vendor | Out-Null
        Set-ItemProperty $driverRecord CreatedVendor 1
    }
    New-Item $displayKey | Out-Null
    Set-ItemProperty $displayKey VDDPATH $displayPath
}
function Remove-DisplayDriver {
    if (!(Test-Path $driverRecord)) { return }
    $record = Get-ItemProperty $driverRecord
    $current = if (Test-Path $displayKey) { (Get-ItemProperty $displayKey).VDDPATH }
    $drivers = @(Get-DisplayDriver)
    $owned = @($drivers | Where-Object {
        $_.Driver -eq $record.Published -and $_.OriginalFileName -eq $record.Original -and
        $_.ProviderName -eq 'MikeTheTech' -and $_.Version -eq '26.12.3.103'
    })
    if (($current -and $current -ne $displayPath) -or (Test-OtherDisplay $record.Published) -or $drivers.Count -ne $owned.Count) {
        Write-Output 'DisplayShared'
        Remove-Item $driverRecord
        return
    }
    if ($owned.Count -eq 1) {
        $device = Get-PnpDevice | Where-Object {
            $_.InstanceId -eq 'SWD\Kivovik\RemoteDisplay' -and $_.HardwareID -contains 'MttVDD'
        }
        if ($device) {
            & "$env:SystemRoot\System32\pnputil.exe" /remove-device $device.InstanceId
            if ($LASTEXITCODE) { throw "Windows 无法移除 Kivovik 虚拟屏设备。($LASTEXITCODE)" }
        }
        # No /force or /uninstall. Windows must refuse removal if another device acquired the package.
        & "$env:SystemRoot\System32\pnputil.exe" /delete-driver $owned[0].Driver
        if ($LASTEXITCODE) { throw "Windows 无法移除虚拟屏驱动，请检查设备使用情况。($LASTEXITCODE)" }
    }
    if ($current -eq $displayPath) {
        Remove-ItemProperty $displayKey VDDPATH
        foreach ($key in $displayKey,$vendor) {
            if ($key -eq $vendor -and !$record.CreatedVendor) { continue }
            $item = Get-Item $key
            if (!$item.ValueCount -and !$item.SubKeyCount) { Remove-Item $key }
        }
    }
    if (Test-Path $displayRoot) {
        Assert-Directory $displayRoot
        if (Test-Path $displayPath) {
            Assert-Directory $displayPath
            $xml = "$displayPath\vdd_settings.xml"
            if (Test-Path -LiteralPath $xml -PathType Leaf) { Remove-Item -LiteralPath $xml }
            Remove-EmptyDirectory $displayPath
        }
        if ($record.CreatedRoot) { Remove-EmptyDirectory $displayRoot }
    }
    Remove-Item $driverRecord
}
