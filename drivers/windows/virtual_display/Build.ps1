# Invoke in an x64 MSVC developer shell. -Wdk can also point to a WDK NuGet package's c folder.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Output,
    [string]$Wdk = $env:WindowsSdkDir
)
$ErrorActionPreference = 'Stop'
if ($env:VSCMD_ARG_TGT_ARCH -ne 'x64') { throw 'Run from an x64 MSVC developer shell.' }
. "$PSScriptRoot\..\DriverPackage.ps1"
$kit = (Resolve-Path -LiteralPath $Wdk).Path
$version = Get-DriverKitVersion $kit
$wdf = "$kit\Include\wdf\umdf\2.25"
$build = (New-Item -ItemType Directory -Force -Path $Output).FullName
$package = (New-Item -ItemType Directory -Force -Path "$build\package").FullName
Push-Location -LiteralPath $build
try {
    $flags = @('/nologo','/std:c++latest','/permissive-','/utf-8','/MT','/O2','/W4','/WX','/guard:cf')
    $idd = "$kit\Include\$version\um\iddcx\1.11"
    if (!(Test-Path -LiteralPath "$idd\IddCx.h")) { throw 'Use an x64 WDK with IddCx 1.11 (10.0.28000 or newer).' }
    $flags += @('/EHsc','/DUNICODE','/D_UNICODE','/D_AMD64_','/DUMDF_USING_NTSTATUS',
        '/DUMDF_VERSION_MAJOR=2','/DUMDF_VERSION_MINOR=25','/DIDDCX_VERSION_MAJOR=1',
        '/DIDDCX_VERSION_MINOR=11','/DIDDCX_MINIMUM_VERSION_REQUIRED=3',
        '/external:W0',"/external:I$wdf","/external:I$idd","/external:I$kit\Include\$version\shared")
    & cl.exe @flags /c "$PSScriptRoot\..\..\..\src\video\display\driver_control.ixx"
    if ($LASTEXITCODE) { throw 'Display control module compilation failed.' }
    & cl.exe @flags /c /reference kivovik.display_control.ifc "$PSScriptRoot\display_modes.ixx"
    if ($LASTEXITCODE) { throw 'Display mode module compilation failed.' }
    & cl.exe @flags /c "$PSScriptRoot\swap_chain.ixx"
    if ($LASTEXITCODE) { throw 'Display swap chain module compilation failed.' }
    & cl.exe @flags /LD /reference kivovik.display_control.ifc /reference kivovik.display_modes.ifc `
        /reference kivovik.display_swap_chain.ifc "$PSScriptRoot\driver.cpp" driver_control.obj display_modes.obj swap_chain.obj `
        "$kit\Lib\wdf\umdf\x64\2.25\WdfDriverStubUm.lib" "$kit\Lib\$version\um\x64\iddcx\1.11\iddcxstub.lib" `
        ntdll.lib kernel32.lib avrt.lib dxgi.lib d3d11.lib d3d12.lib `
        /link /guard:cf /DYNAMICBASE /NXCOMPAT /CETCOMPAT /IMPLIB:KivovikDisplay.lib "/OUT:$package\KivovikDisplay.dll"
    if ($LASTEXITCODE) { throw 'Display driver build failed.' }
    New-DriverPackage $kit $version $PSScriptRoot KivovikDisplay
} finally {
    Pop-Location
}
