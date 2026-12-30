# Run in an x64 VS developer shell after building the Release target.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Build,
    [Parameter(Mandatory)][string]$Output,
    [string]$ISCC = 'ISCC.exe',
    [string]$Chinese,
    [Parameter(Mandatory)][string]$Driver,
    [string]$HidDriver,
    [string]$Qt = $env:QTDIR,
    [string]$Wdk = $env:WindowsSdkDir
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..\..").Path
$hidSigner = $null
if ($HidDriver) {
    $HidDriver = (Resolve-Path -LiteralPath $HidDriver).Path
    foreach ($file in 'KivovikHid.inf','KivovikHid.dll','KivovikHid.cat') {
        if (!(Test-Path -LiteralPath "$HidDriver\$file" -PathType Leaf)) { throw "Missing HID package file $file" }
    }
    if ((Get-AuthenticodeSignature -LiteralPath "$HidDriver\KivovikHid.cat").Status -ne 'Valid') {
        throw 'Use a signed KivovikHid package for the optional keyboard and mouse installer.'
    }
}
$Build = (Resolve-Path $Build).Path
$Output = (New-Item -ItemType Directory -Force -Path $Output).FullName
$cache = Get-Content "$Build\CMakeCache.txt" -Raw
if ($cache -notmatch '(?m)^CMAKE_BUILD_TYPE:\w+=Release\s*$') { throw 'Build a Release tree first.' }
if (!$Qt -and $cache -match '(?m)^Qt6_DIR:\w+=(.+)$') { $Qt = Join-Path $Matches[1].Trim() '..\..\..' }
$Qt = (Resolve-Path $Qt).Path
$info = (Get-Item "$Build\Kivovik.exe").VersionInfo
$version = $info.ProductVersion
$project = Get-Content -LiteralPath "$root\CMakeLists.txt" -Raw
if ($version -notmatch '^\d+\.\d+\.\d+$' -or !$project.Contains("project(Kivovik VERSION $version ") -or
    $project -notmatch 'set\(KIVOVIK_PRERELEASE "(-preview\.[1-9]\d*|)"\)' -or
    $info.FileVersion -cne "$version$($Matches[1])") {
    throw 'Rebuild Kivovik before packaging.'
}
$id = [guid]::NewGuid().ToString('N')
$stage = Join-Path $Output "stage-$id"
if (!$HidDriver) {
    # Build the signer and the exact payload together, outside the installed application tree.
    $localHid = Join-Path $Output "hid-$id"
    & "$root\drivers\windows\virtual_hid\Build.ps1" -Output $localHid -Wdk $Wdk
    $HidDriver = Join-Path $localHid 'package'
    $hidSigner = Join-Path $localHid 'KivovikHidSign.exe'
    if (!(Test-Path -LiteralPath $hidSigner -PathType Leaf)) { throw 'Missing local HID signer.' }
}
New-Item -ItemType Directory -Path "$stage\licenses","$stage\docs" | Out-Null
foreach ($name in 'Kivovik','KivovikService','KivovikStream','KivovikWorker') {
    Copy-Item "$Build\$name.exe" $stage
}
foreach ($lib in 'avcodec-62','avutil-60','swscale-9','swresample-6') {
    Copy-Item "$Build\$lib.dll" $stage
}
Copy-Item "$root\LICENSE","$root\README.md" $stage
Copy-Item "$root\docs\third-party.md" "$stage\docs"
foreach ($license in 'AMF','FFmpeg','IntelVPL','KCP','NVENC','Opus') {
    Copy-Item "$Build\licenses\$license.txt" "$stage\licenses"
}
foreach ($module in 'qtbase','qtdeclarative','qtsvg') {
    $notice = @(Get-Item "$Qt\sbom\$module-*.cdx.json")
    if ($notice.Count -ne 1) { throw "Missing Qt notices for $module" }
    Copy-Item $notice[0].FullName "$stage\licenses"
}
$crt = @(Get-Item "$env:VCToolsRedistDir\x64\Microsoft.VC*.CRT")
if ($crt.Count -ne 1) { throw 'Use an x64 VS developer shell.' }
Copy-Item "$($crt[0].FullName)\*.dll" $stage
$imports = Join-Path $Output "qml-$id"
# Windows 10+ includes D3DCompiler_47, and our D3D11 shaders do not require DXC.
& "$Qt\bin\windeployqt.exe" --release --no-compiler-runtime --no-translations `
    --no-system-d3d-compiler --no-system-dxc-compiler --qmldir "$root\qml" --qml-deploy-dir $imports `
    --dir $stage "$stage\Kivovik.exe"
if ($LASTEXITCODE) { throw 'Qt deployment failed.' }

# Only omit loose assets when their own module directs Qt to the DLL resources.
$embedded = @{}
foreach ($descriptor in Get-ChildItem -LiteralPath $imports -File -Recurse -Filter qmldir) {
    $module = $descriptor.DirectoryName
    $uri = $module.Substring($imports.Length).Replace('\','/')
    $embedded[$module] = (Get-Content -LiteralPath $descriptor.FullName) -ccontains "prefer :/qt-project.org/imports$uri/"
}
$resources = foreach ($file in Get-ChildItem -LiteralPath $imports -File -Recurse) {
    $relative = 'qml\' + $file.FullName.Substring($imports.Length + 1)
    $module = $file.DirectoryName
    while ($module -ne $imports -and !$embedded.ContainsKey($module)) { $module = [IO.Path]::GetDirectoryName($module) }
    if ($embedded[$module] -and $file.Extension -in '.qml','.png','.qmltypes') {
        $content = (Get-FileHash -LiteralPath $file.FullName -Algorithm MD5).Hash
        "$relative|$content"
    } else {
        $destination = Join-Path $stage $relative
        [void][IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($destination))
        Copy-Item -LiteralPath $file.FullName -Destination $destination
    }
}
Set-Content -LiteralPath "$stage-QtResources.txt" -Value @($resources) -Encoding UTF8
Set-Content "$stage\qt.conf" "[Paths]`r`nPrefix=.`r`nPlugins=.`r`nQmlImports=qml" -Encoding ascii
foreach ($file in 'qml\QtQuick\Controls\FluentWinUI3\qmldir','tls\qschannelbackend.dll','platforms\qwindows.dll','Qt6QuickControls2.dll','vcruntime140.dll') {
    if (!(Test-Path "$stage\$file")) { throw "Missing runtime file $file" }
}
$Driver = (Resolve-Path $Driver).Path
if (!(Select-String -Path "$Driver\MttVDD.inf" -SimpleMatch '26.12.3.103')) { throw 'Use MttVDD 26.12.3 x64.' }
foreach ($scriptFile in 'Maintenance.ps1','Firewall.ps1','VirtualDisplay.ps1','VirtualHid.ps1','VirtualHidTrust.ps1') {
    Copy-Item -LiteralPath "$PSScriptRoot\$scriptFile" -Destination $stage
}
Copy-Item "$Driver\LICENSE.txt" "$stage\licenses\MttVDD.txt"
# The upgrade manifest is for files in the selected client directory only.
Get-ChildItem -LiteralPath $stage -File -Recurse |
    Where-Object { $_.Extension -ne '.ps1' -and $_.Name -notin 'KivovikService.exe','KivovikWorker.exe','KivovikStream.exe' } |
    ForEach-Object {
        $relative = $_.FullName.Substring($stage.Length + 1)
        $content = (Get-FileHash -LiteralPath $_.FullName -Algorithm MD5).Hash
        "$relative|$content"
    } |
    Set-Content -LiteralPath "$stage-RuntimeFiles.txt" -Encoding UTF8
$argsForCompiler = @("/DDriver=$Driver","/DStage=$stage","/DVersion=$version","/DDisplayVersion=$($info.FileVersion)","/DOutput=$Output")
$argsForCompiler += "/DHidDriver=$HidDriver"
if ($hidSigner) { $argsForCompiler += "/DHidSigner=$hidSigner" }
if ($Chinese) { $argsForCompiler += "/DChinese=$((Resolve-Path $Chinese).Path)" }
& $ISCC @argsForCompiler "$PSScriptRoot\Setup.iss"
if ($LASTEXITCODE) { throw 'Inno Setup compilation failed.' }
