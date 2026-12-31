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
    & cl.exe @flags /c "$PSScriptRoot\reports.ixx"
    if ($LASTEXITCODE) { throw 'Report module compilation failed.' }
    & cl.exe @flags /LD /DUNICODE /D_UNICODE /DUMDF_VERSION_MAJOR=2 /DUMDF_VERSION_MINOR=25 /DUMDF_USING_NTSTATUS /D_AMD64_ `
        /external:W0 "/external:I$wdf" "/external:I$kit\Include\$version\km" "/external:I$kit\Include\$version\shared" `
        /reference kivovik.hid_reports.ifc "$PSScriptRoot\driver.cpp" reports.obj `
        "$kit\Lib\wdf\umdf\x64\2.25\WdfDriverStubUm.lib" ntdll.lib advapi32.lib kernel32.lib `
        /link /guard:cf /DYNAMICBASE /NXCOMPAT /CETCOMPAT /IMPLIB:KivovikHid.lib "/OUT:$package\KivovikHid.dll"
    if ($LASTEXITCODE) { throw 'HID driver build failed.' }
    New-DriverPackage $kit $version $PSScriptRoot KivovikHid
} finally {
    Pop-Location
}
