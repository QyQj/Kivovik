function Test-LegacyLayout {
    $app = Get-Item -LiteralPath "$legacyDir\Kivovik.exe"
    if ($app.VersionInfo.ProductName -ne 'Kivovik' -or [version]$app.VersionInfo.ProductVersion -gt $PackageVersion) {
        throw '无法确认旧安装目录属于兼容版本的 Kivovik，请检查后重试。'
    }
    foreach ($child in Get-ChildItem -LiteralPath $legacyDir -Recurse -Force) {
        if ($child.Attributes -band [IO.FileAttributes]::ReparsePoint) {
            throw "旧安装目录中存在文件链接，已停止迁移。$($child.FullName)"
        }
    }
}

function Move-LegacyInstall($Services) {
    Test-LegacyLayout
    Update-ServiceDirectory $Services
    # Only remove files shipped by the package. Leave any user-created files in place.
    $files = @(Get-Content -LiteralPath "$PSScriptRoot\RuntimeFiles.txt" -Encoding UTF8 |
        ForEach-Object { $_.Split('|')[0] })
    if ($splitInstall) {
        # The split client's directory did not own service executables or maintenance scripts.
        $files = $files | Where-Object { $_ -notlike '*.ps1' -and $_ -notin 'KivovikService.exe','KivovikWorker.exe','KivovikStream.exe' }
    }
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
