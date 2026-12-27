function Test-LegacyLayout {
    $app = Get-Item -LiteralPath "$legacyDir\Kivovik.exe"
    if ($app.VersionInfo.ProductName -ne 'Kivovik' -or [version]$app.VersionInfo.ProductVersion -gt $PackageVersion) {
        throw '无法确认旧安装目录属于兼容版本的 Kivovik，请检查后重试。'
    }
    foreach ($name in 'Kivovik.ini','logs') {
        if ((Test-Path -LiteralPath "$legacyDir\$name") -and (Test-Path -LiteralPath "$homeDir\$name")) {
            throw "新旧目录中同时存在 $name，请先确认保留哪一份。"
        }
    }
    if (Test-Path "$legacyDir\logs") { Assert-Directory "$legacyDir\logs" }
    foreach ($child in Get-ChildItem -LiteralPath $legacyDir -Recurse -Force) {
        if ($child.Attributes -band [IO.FileAttributes]::ReparsePoint) {
            throw "旧安装目录中存在文件链接，已停止迁移。$($child.FullName)"
        }
    }
}

function Move-LegacyInstall($Services, $Folder) {
    Test-LegacyLayout
    foreach ($service in $Services) {
        $command = '"{0}\{1}.exe"' -f $homeDir,$service.Name
        if ($service.PathName -eq $command) { continue }
        $result = Invoke-CimMethod -InputObject $service -MethodName Change -Arguments @{ PathName = $command }
        if ($result.ReturnValue) { throw "无法更新 $($service.Name) 的服务路径。($($result.ReturnValue))" }
    }
    if ($Folder) {
        $name = 'Kivovik - Desktop'
        $definition = $Folder.GetTask($name).Definition
        $action = $definition.Actions.Item(1)
        $action.Path = "$homeDir\Kivovik.exe"
        $action.WorkingDirectory = $homeDir
        # TASK_UPDATE keeps the original interactive logon principal and triggers.
        [void]$Folder.RegisterTaskDefinition($name,$definition,4,$definition.Principal.UserId,$null,3,$null)
    }
    foreach ($name in 'Kivovik.ini','logs') {
        if (Test-Path -LiteralPath "$legacyDir\$name") {
            Move-Item -LiteralPath "$legacyDir\$name" -Destination $homeDir
        }
    }
    if (Test-Path $bootKey) {
        $preferences = (Get-ItemProperty $bootKey).PreferencesDirectory
        if ($preferences -and $preferences.Replace('/','\') -eq $legacyDir) {
            Set-ItemProperty $bootKey PreferencesDirectory $homeDir
        }
    }

    # Only remove files shipped by the package. Leave any user-created files in place.
    $files = @(Get-Content -LiteralPath "$PSScriptRoot\RuntimeFiles.txt" -Encoding UTF8 |
        ForEach-Object { $_.Split('|')[0] })
    $files += 'KivovikDisplay.exe','KivovikUser.exe','Update.ps1','unins000.exe','unins000.dat','unins000.msg'
    foreach ($file in $files) {
        if ($file -eq 'Kivovik.exe') { continue }
        $path = Join-Path $legacyDir $file
        if (Test-Path -LiteralPath $path -PathType Leaf) { Remove-Item -LiteralPath $path -Force }
    }
    $directories = [Collections.Generic.HashSet[string]]::new()
    foreach ($file in $files) {
        $parent = [IO.Path]::GetDirectoryName($file)
        while ($parent -and $directories.Add($parent)) {
            $parent = [IO.Path]::GetDirectoryName($parent)
        }
    }
    foreach ($relative in ($directories | Sort-Object -Descending)) {
        $path = Join-Path $legacyDir $relative
        if (Test-Path -LiteralPath $path -PathType Container) { Remove-EmptyDirectory $path }
    }
    Remove-Item -LiteralPath "$legacyDir\Kivovik.exe"
    Remove-EmptyDirectory $legacyDir
}
