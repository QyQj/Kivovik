# Invoke in an x64 MSVC developer shell. -Wdk can also point to a WDK NuGet package's c folder.
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$Output,
    [string]$Wdk = $env:WindowsSdkDir
)
$ErrorActionPreference = 'Stop'
if ($env:VSCMD_ARG_TGT_ARCH -ne 'x64') { throw 'Run from an x64 MSVC developer shell.' }
$version = $env:WindowsSDKVersion.TrimEnd('\')
$kit = (Resolve-Path -LiteralPath $Wdk).Path
$wdf = "$kit\Include\wdf\umdf\2.25"
$verify = "$kit\tools\$version\x64\InfVerif.exe"
$catalog = "$kit\bin\$version\x86\Inf2Cat.exe"
foreach ($file in @("$wdf\wdf.h", "$kit\Include\$version\km\hidport.h", $verify, $catalog)) {
    if (!(Test-Path -LiteralPath $file -PathType Leaf)) { throw "Missing WDK file $file" }
}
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
    Copy-Item -LiteralPath "$PSScriptRoot\KivovikHid.inf" -Destination $package
    & $verify /w "$package\KivovikHid.inf"
    if ($LASTEXITCODE) { throw 'HID driver INF validation failed.' }
    & $catalog "/driver:$package" /os:10_RS5_X64,10_19H1_X64,10_VB_X64,10_CO_X64,10_NI_X64,10_GE_X64
    if ($LASTEXITCODE) { throw 'HID driver catalog generation failed.' }
    Write-Output "Unsigned driver package $package"
    & rc.exe /nologo /fo signer.res "$PSScriptRoot\signer.rc"
    if ($LASTEXITCODE) { throw 'Embedding the HID package failed.' }
    & cl.exe @flags /EHsc /c "$env:VCToolsInstallDir\modules\std.ixx"
    if ($LASTEXITCODE) { throw 'Signing tool standard library compilation failed.' }
    & cl.exe @flags /EHsc /DUNICODE /D_UNICODE /reference std.ifc "$PSScriptRoot\signer.cpp" std.obj signer.res `
        ncrypt.lib crypt32.lib ole32.lib /link /guard:cf /DYNAMICBASE /NXCOMPAT /CETCOMPAT /OUT:KivovikHidSign.exe
    if ($LASTEXITCODE) { throw 'Local HID signing tool build failed.' }
    Write-Output "Local signing tool $build\KivovikHidSign.exe"
} finally {
    Pop-Location
}
