#Requires -RunAsAdministrator
$driverRecord = 'HKLM:\SOFTWARE\Kivovik.Setup'
$vendor = 'HKLM:\SOFTWARE\MikeTheTech'
$displayKey = "$vendor\VirtualDisplayDriver"
$targetVersion = [version]'26.12.3.103'
$displayRoot = Join-Path ([Environment]::GetFolderPath('CommonApplicationData')) 'Kivovik'
$oldDisplayPath = "$env:ProgramFiles\Kivovik\VirtualDisplay"
$displayPath = "$displayRoot\VirtualDisplay"

function Initialize-DisplayRoot {
    $Path = $displayRoot
    if (!(Test-Path -LiteralPath $Path)) {
        $acl = New-Object Security.AccessControl.DirectorySecurity
        $acl.SetSecurityDescriptorSddlForm('O:BAD:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)(A;OICI;FRFX;;;BU)(A;OICI;FRFX;;;SU)')
        [void][IO.Directory]::CreateDirectory($Path, $acl)
    }
    Assert-Directory $Path
    $acl = Get-Acl -LiteralPath $Path
    $owners = 'S-1-5-18','S-1-5-32-544'
    if (!$acl.AreAccessRulesProtected -or $acl.GetOwner([Security.Principal.SecurityIdentifier]).Value -notin $owners) {
        throw "虚拟屏配置目录权限异常，请检查 $Path 。"
    }
    foreach ($rule in $acl.GetAccessRules($true,$true,[Security.Principal.SecurityIdentifier])) {
        if ($rule.AccessControlType -ne 'Allow' -or
            ($rule.IdentityReference.Value -notin $owners -and ([int]$rule.FileSystemRights -band (-bnot 0x1200a9)))) {
            throw "虚拟屏配置目录允许非管理员写入，请检查 $Path 。"
        }
    }
}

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

function Test-DisplayConfigured($Record, $Current) {
    if (!$Record -or !$Record.Published -or !$Record.Original -or $Record.Configured -eq 0) { return $false }
    # Older installers have no completion flag. Only accept a live private directory.
    if ($Current -ne $displayPath -and ($Current -ne $oldDisplayPath -or $null -ne $Record.Configured)) {
        return $false
    }
    if (!(Test-Path -LiteralPath $Current)) { return $false }
    Assert-Directory $Current
    return $true
}

function Write-DisplayStatus {
    if ((Test-Path $driverRecord) -and (Test-Path $displayKey) -and
        (Test-DisplayConfigured (Get-ItemProperty $driverRecord) (Get-ItemProperty $displayKey).VDDPATH)) {
        Write-Output 'DisplayConfigured'
        return
    }
    $known = @(Get-DisplayDriver | Where-Object ProviderName -eq 'MikeTheTech' |
        Sort-Object { [version]$_.Version } -Descending)
    if ($known.Count -and [version]$known[0].Version -lt $targetVersion) {
        Write-Output "OlderDriver=$($known[0].Version)"
    } elseif (Test-Path $displayKey) {
        $current = (Get-ItemProperty $displayKey).VDDPATH
        if ($current -and $current -ne $displayPath) { Write-Output 'ExternalConfig' }
    }
}

function Backup-DisplayDriver($Drivers, [string]$PreviousPath) {
    $previous = if ($PreviousPath) { $PreviousPath } else { 'C:\VirtualDisplayDriver' }
    if ($previous -notmatch '^[a-z]:\\' -or [IO.DriveInfo]::new($previous.Substring(0,3)).DriveType -ne 'Fixed') {
        throw '旧驱动配置不在本地固定磁盘上，未升级。'
    }
    $xml = $null
    if (Test-Path -LiteralPath $previous) {
        Assert-Directory $previous
        $candidate = Join-Path $previous 'vdd_settings.xml'
        if (Test-Path -LiteralPath $candidate) {
            $item = Get-Item -LiteralPath $candidate -Force
            if ($item.PSIsContainer -or ($item.Attributes -band [IO.FileAttributes]::ReparsePoint)) {
                throw '原配置文件不是普通文件，未升级。'
            }
            $xml = $candidate
        }
    }
    $backups = Join-Path $displayRoot 'Backups'
    if (Test-Path $backups) { Assert-Directory $backups }
    $complete = Join-Path $backups ("MttVDD-" + (Get-Date -Format 'yyyyMMdd-HHmmss-fff'))
    $backup = "$complete.partial"
    New-Item -ItemType Directory -Path $backup | Out-Null
    try {
        if ($xml) { Copy-Item -LiteralPath $xml -Destination $backup }
        foreach ($driver in $Drivers) {
            $inf = $driver.Driver
            if ($inf -notmatch '^oem\d+\.inf$') { throw '无法确定旧驱动发布名。' }
            $destination = Join-Path $backup $inf
            New-Item -ItemType Directory -Path $destination | Out-Null
            & "$env:SystemRoot\System32\pnputil.exe" /export-driver $inf $destination
            if ($LASTEXITCODE -or !(Get-ChildItem -LiteralPath $destination -Recurse -Filter MttVDD.inf)) {
                throw "旧驱动 $inf 导出失败，未升级。"
            }
        }
        if (Test-Path $displayKey) {
            & "$env:SystemRoot\System32\reg.exe" export 'HKLM\SOFTWARE\MikeTheTech\VirtualDisplayDriver' "$backup\settings.reg"
            if ($LASTEXITCODE) { throw '驱动注册表配置备份失败，未升级。' }
        }
        $Drivers | Select-Object Driver,Version,ProviderName,OriginalFileName |
            Export-Csv -LiteralPath "$backup\drivers.csv" -NoTypeInformation -Encoding UTF8
        Set-Content -LiteralPath "$backup\original-path.txt" -Value $previous -Encoding UTF8
        [IO.Directory]::Move($backup,$complete)
    } catch {
        Remove-EmptyDirectory $backup
        Remove-EmptyDirectory $backups
        throw "旧版 MttVDD 备份失败，未升级。$($_.Exception.Message)"
    }
    Write-Output "Backup=$complete"
}

function Move-DisplayConfiguration {
    if (!(Test-Path $driverRecord) -or !(Test-Path $displayKey)) { return }
    if ((Get-ItemProperty $displayKey).VDDPATH -ne $oldDisplayPath) { return }
    if (!(Test-DisplayConfigured (Get-ItemProperty $driverRecord) $oldDisplayPath)) {
        throw '旧版虚拟屏配置不完整，未执行迁移。'
    }
    Initialize-DisplayRoot
    if (Test-Path $displayPath) { throw '新旧虚拟屏配置同时存在，未覆盖。' }
    New-Item -Type Directory $displayPath | Out-Null
    $xml = "$oldDisplayPath\vdd_settings.xml"
    if (Test-Path $xml) { Copy-Item -LiteralPath $xml -Destination $displayPath }
    Set-ItemProperty $displayKey VDDPATH $displayPath
    if (Test-Path $xml) { Remove-Item -LiteralPath $xml }
    Remove-EmptyDirectory $oldDisplayPath
    if ($homeDir -ne "$env:ProgramFiles\Kivovik") { Remove-EmptyDirectory "$env:ProgramFiles\Kivovik" }
}

function Install-DisplayDriver([string]$Source, [switch]$Upgrade, [switch]$SwitchPath) {
    $record = if (Test-Path $driverRecord) { Get-ItemProperty $driverRecord }
    $current = if (Test-Path $displayKey) { (Get-ItemProperty $displayKey).VDDPATH }
    if (Test-DisplayConfigured $record $current) { return }
    if ($record.Configured -eq 1 -or ($record -and $current -eq $oldDisplayPath) -or
        (($null -ne $record.Configured -or $record.PreviousPath) -and
         $current -ne $displayPath -and "$current" -ne "$($record.PreviousPath)")) {
        throw '虚拟屏配置已从外部更改，未覆盖原设置。'
    }
    $drivers = @(Get-DisplayDriver)
    if ((Test-OtherDisplay) -or ($drivers | Where-Object ProviderName -ne 'MikeTheTech')) {
        throw '检测到其他 MttVDD 设备或未知驱动，未更改共享配置。'
    }
    $active = @($drivers | Where-Object { [version]$_.Version -ge $targetVersion })
    if ($active.Count -gt 1) { throw '存在多个兼容的虚拟屏驱动，请先确认使用的版本。' }
    if ($drivers.Count -and !$active.Count -and !$Upgrade) { throw '未确认旧驱动升级，已保留原状。' }
    if ($current -and $current -ne $displayPath -and !$Upgrade -and !$SwitchPath) {
        throw '已有外部虚拟屏配置，未切换其全机路径。'
    }
    Initialize-DisplayRoot
    if ($record -and ($active.Count -ne 1 -or
        ($record.Published -and $record.Published -ne $active[0].Driver) -or
        ($record.Original -and $record.Original -ne $active[0].OriginalFileName))) {
        throw '虚拟屏安装中断后驱动已变更，请先确认驱动程序存储。'
    }
    $existing = Test-Path $displayPath
    if ($existing) {
        Assert-Directory $displayPath
        if (!$record.Published -or !$record.Original -or $null -eq $record.Added -or
            (Get-ChildItem -LiteralPath $displayPath -Force)) {
            throw '已存在独立虚拟屏目录，未覆盖其中的配置。'
        }
    }
    $added = !$active.Count
    if ($added) {
        if ($drivers.Count) { Backup-DisplayDriver $drivers $current }
        # Keep pre-existing packages in the store. New software devices select their driver through PnP.
        & "$env:SystemRoot\System32\pnputil.exe" /add-driver "$Source\MttVDD.inf"
        if ($LASTEXITCODE) { throw "Windows 未接受虚拟屏驱动，请检查驱动签名和发布者信任。($LASTEXITCODE)" }
        $active = @(Get-DisplayDriver | Where-Object {
            $_.ProviderName -eq 'MikeTheTech' -and [version]$_.Version -eq $targetVersion
        })
    }
    if ($active.Count -ne 1 -or $active[0].Driver -notmatch '^oem\d+\.inf$') {
        throw '无法唯一确认 MttVDD 驱动，请检查 Windows 驱动程序存储。'
    }
    if (!(Test-Path $driverRecord)) { New-Item $driverRecord | Out-Null }
    if ($null -eq $record.Added) { Set-ItemProperty $driverRecord Added ([int]$added) }
    Set-ItemProperty $driverRecord Published $active[0].Driver
    Set-ItemProperty $driverRecord Original $active[0].OriginalFileName
    if ($current -and !$record.PreviousPath -and ($current -ne $displayPath -or !$record)) {
        Set-ItemProperty $driverRecord PreviousPath $current
    }
    Set-ItemProperty $driverRecord Configured 0
    if (!$existing) { New-Item -Type Directory $displayPath | Out-Null }
    if (!(Test-Path $vendor)) {
        New-Item $vendor | Out-Null
        Set-ItemProperty $driverRecord CreatedVendor 1
    }
    if (!(Test-Path $displayKey)) {
        New-Item $displayKey | Out-Null
        Set-ItemProperty $driverRecord CreatedKey 1
    }
    Set-ItemProperty $displayKey VDDPATH $displayPath
    Set-ItemProperty $driverRecord Configured 1
}
function Remove-DisplayDriver([switch]$KeepPackage) {
    if (!(Test-Path $driverRecord)) { return }
    $record = Get-ItemProperty $driverRecord
    $current = if (Test-Path $displayKey) { (Get-ItemProperty $displayKey).VDDPATH }
    if ($current -eq $oldDisplayPath) {
        $displayPath = $oldDisplayPath
        $displayRoot = Split-Path $oldDisplayPath
    }
    if (!$record.Published -or !$record.Original -or
        ($null -eq $record.Added -and !(Test-DisplayConfigured $record $current))) {
        Write-Output 'DisplayShared'
        return
    }
    $drivers = @(Get-DisplayDriver)
    $owned = @($drivers | Where-Object {
        $_.Driver -eq $record.Published -and $_.OriginalFileName -eq $record.Original -and
        $_.ProviderName -eq 'MikeTheTech' -and $_.Version -eq '26.12.3.103'
    })
    $device = Get-PnpDevice | Where-Object {
        $_.InstanceId -eq 'SWD\Kivovik\RemoteDisplay' -and $_.HardwareID -contains 'MttVDD'
    }
    if ($device) {
        & "$env:SystemRoot\System32\pnputil.exe" /remove-device $device.InstanceId
        if ($LASTEXITCODE) { throw "Windows 无法移除 Kivovik 虚拟屏设备。($LASTEXITCODE)" }
    }
    $shared = Test-OtherDisplay $record.Published
    if ($shared -or ($current -and $current -ne $displayPath) -or
        ($drivers.Count -and !$owned.Count -and $record.Added -ne 0)) {
        Write-Output 'DisplayShared'
        if ($shared -and $current -eq $displayPath) {
            Remove-Item $driverRecord
            return
        }
    } elseif (!$KeepPackage -and $record.Added -ne 0 -and $owned.Count -eq 1) {
        # No /force or /uninstall. Windows must refuse removal if another device acquired the package.
        & "$env:SystemRoot\System32\pnputil.exe" /delete-driver $owned[0].Driver
        if ($LASTEXITCODE) { throw "Windows 无法移除虚拟屏驱动，请检查设备使用情况。($LASTEXITCODE)" }
    }
    if ($current -eq $displayPath) {
        if ($record.PreviousPath) {
            Set-ItemProperty $displayKey VDDPATH $record.PreviousPath
        } else {
            Remove-ItemProperty $displayKey VDDPATH
        }
        foreach ($key in $displayKey,$vendor) {
            if ($key -eq $displayKey -and $null -ne $record.Added -and !$record.CreatedKey) { continue }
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
        if ($displayRoot -ne $homeDir) { Remove-EmptyDirectory $displayRoot }
    }
    Remove-Item $driverRecord
}
