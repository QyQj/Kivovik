# Run in an x64 VS developer shell after building the Release target.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Build,
    [Parameter(Mandatory)][string]$Output,
    [string]$ISCC = 'ISCC.exe',
    [string]$Chinese,
    [Parameter(Mandatory)][string]$Driver,
    [string]$Qt = $env:QTDIR
)
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot\..\..").Path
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
$stage = Join-Path $Output ("stage-" + [guid]::NewGuid().ToString('N'))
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
# Windows 10+ includes D3DCompiler_47, and our D3D11 shaders do not require DXC.
& "$Qt\bin\windeployqt.exe" --release --no-compiler-runtime --no-translations `
    --no-system-d3d-compiler --no-system-dxc-compiler --qmldir "$root\qml" --dir $stage "$stage\Kivovik.exe"
if ($LASTEXITCODE) { throw 'Qt deployment failed.' }
Set-Content "$stage\qt.conf" "[Paths]`r`nPrefix=.`r`nPlugins=.`r`nQmlImports=qml" -Encoding ascii
foreach ($file in 'qml\QtQuick\Controls\FluentWinUI3\qmldir','tls\qschannelbackend.dll','platforms\qwindows.dll','Qt6QuickControls2.dll','vcruntime140.dll') {
    if (!(Test-Path "$stage\$file")) { throw "Missing runtime file $file" }
}
$Driver = (Resolve-Path $Driver).Path
if (!(Select-String -Path "$Driver\MttVDD.inf" -SimpleMatch '26.12.3.103')) { throw 'Use MttVDD 26.12.3 x64.' }
Copy-Item "$PSScriptRoot\Maintenance.ps1","$PSScriptRoot\Firewall.ps1","$PSScriptRoot\VirtualDisplay.ps1" $stage
Copy-Item "$Driver\LICENSE.txt" "$stage\licenses\MttVDD.txt"
Get-ChildItem -LiteralPath $stage -File -Recurse |
    ForEach-Object {
        $relative = $_.FullName.Substring($stage.Length + 1)
        $content = (Get-FileHash -LiteralPath $_.FullName -Algorithm MD5).Hash
        "$relative|$content"
    } |
    Set-Content -LiteralPath "$stage-RuntimeFiles.txt" -Encoding UTF8
$argsForCompiler = @("/DDriver=$Driver","/DStage=$stage","/DVersion=$version","/DDisplayVersion=$($info.FileVersion)","/DOutput=$Output")
if ($Chinese) { $argsForCompiler += "/DChinese=$((Resolve-Path $Chinese).Path)" }
& $ISCC @argsForCompiler "$PSScriptRoot\Setup.iss"
if ($LASTEXITCODE) { throw 'Inno Setup compilation failed.' }
