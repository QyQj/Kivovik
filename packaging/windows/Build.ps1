# Run in an x64 VS developer shell after building the Release target.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Build,
    [Parameter(Mandatory)][string]$Output,
    [string]$ISCC = 'ISCC.exe',
    [string]$Chinese,
    [string]$DisplayDriver,
    [string]$HidDriver,
    [string]$Qt = $env:QTDIR,
    [string]$Wdk = $env:WindowsSdkDir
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
$id = [guid]::NewGuid().ToString('N')
$stage = Join-Path $Output "stage-$id"
$argsForCompiler = @("/DStage=$stage","/DVersion=$version","/DDisplayVersion=$($info.FileVersion)","/DOutput=$Output")
foreach ($kind in 'Display','Hid') {
    $name = "Kivovik$kind"
    $package = if ($kind -eq 'Display') { $DisplayDriver } else { $HidDriver }
    if ($package) {
        $package = (Resolve-Path -LiteralPath $package).Path
        foreach ($extension in 'inf','dll','cat') {
            if (!(Test-Path -LiteralPath "$package\$name.$extension" -PathType Leaf)) {
                throw "Missing driver file $name.$extension"
            }
        }
        if ((Get-AuthenticodeSignature -LiteralPath "$package\$name.cat").Status -ne 'Valid') {
            throw "Use a signed $name package."
        }
    } else {
        # The signer embeds this build's exact payload and never ships in the application directory.
        $component = $kind.ToLowerInvariant()
        $local = Join-Path $Output "$component-$id"
        & "$root\drivers\windows\virtual_$component\Build.ps1" -Output $local -Wdk $Wdk
        $package = Join-Path $local 'package'
        $signer = Join-Path $local "$($name)Sign.exe"
        if (!(Test-Path -LiteralPath $signer -PathType Leaf)) { throw "Missing local $name signer." }
        $argsForCompiler += "/D$($kind)Signer=$signer"
    }
    $argsForCompiler += "/D$($kind)Driver=$package"
}
New-Item -ItemType Directory -Path "$stage\licenses","$stage\docs" | Out-Null
$services = 'KivovikService.exe','KivovikStream.exe','KivovikWorker.exe'
foreach ($file in @('Kivovik.exe') + $services) {
    Copy-Item "$Build\$file" $stage
}
$ffmpeg = 'avcodec-62.dll','avutil-60.dll','swscale-9.dll','swresample-6.dll'
foreach ($lib in $ffmpeg) {
    Copy-Item "$Build\$lib" $stage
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
$scripts = 'Maintenance.ps1','Firewall.ps1','VirtualDriver.ps1','VirtualDriverTrust.ps1'
foreach ($scriptFile in $scripts) {
    Copy-Item -LiteralPath "$PSScriptRoot\$scriptFile" -Destination $stage
}
Copy-Item "$root\drivers\windows\virtual_display\LICENSE.txt" "$stage\licenses\MttVDD.txt"

Get-ChildItem -LiteralPath $stage -File -Recurse |
    ForEach-Object {
        $relative = $_.FullName.Substring($stage.Length + 1)
        $content = (Get-FileHash -LiteralPath $_.FullName -Algorithm MD5).Hash
        "$relative|$content"
    } |
    Set-Content -LiteralPath "$stage-RuntimeFiles.txt" -Encoding UTF8
# A new uninstall log does not inherit ownership of existing client directories.
Get-ChildItem -LiteralPath $stage -Directory -Recurse | Sort-Object FullName -Descending |
    ForEach-Object { 'Type: dirifempty; Name: "{app}' + $_.FullName.Substring($stage.Length) + '"' } |
    Set-Content -LiteralPath "$stage-ClientDirs.iss" -Encoding UTF8

# These two layouts are used only to identify files installed by split-directory releases.
$legacyScripts = 'Maintenance.ps1','Firewall.ps1','VirtualDisplay.ps1','VirtualHid.ps1','VirtualHidTrust.ps1'
$legacyCore = $services + $legacyScripts + $ffmpeg + @(
    'Qt6Core.dll','Qt6Network.dll','qt.conf','networkinformation\qnetworklistmanager.dll','tls\qschannelbackend.dll',
    'msvcp140.dll','msvcp140_1.dll','msvcp140_atomic_wait.dll','vcruntime140.dll','vcruntime140_1.dll'
)
$legacyMachine = $services + $legacyScripts + @('Kivovik.exe','qt.conf','networkinformation\qnetworklistmanager.dll',
    'platforms\qwindows.dll','tls\qcertonlybackend.dll','tls\qschannelbackend.dll')
$legacyMachine += Get-ChildItem -LiteralPath $stage -File -Filter '*.dll' | Select-Object -ExpandProperty Name
Set-Content -LiteralPath "$stage-LegacyCoreFiles.txt" -Value $legacyCore -Encoding UTF8
Set-Content -LiteralPath "$stage-LegacyMachineFiles.txt" -Value $legacyMachine -Encoding UTF8

if ($Chinese) { $argsForCompiler += "/DChinese=$((Resolve-Path $Chinese).Path)" }
& $ISCC @argsForCompiler "$PSScriptRoot\Setup.iss"
if ($LASTEXITCODE) { throw 'Inno Setup compilation failed.' }
