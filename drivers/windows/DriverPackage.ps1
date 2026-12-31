function Get-DriverKitVersion([string]$Kit) {
    # A NuGet WDK may have a different build number from the developer shell's SDK.
    $version = Get-ChildItem -LiteralPath "$Kit\Include" -Directory |
        Where-Object { $_.Name -match '^10\.0\.\d+\.\d+$' } |
        Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1 -ExpandProperty Name
    if (!$version) { throw "No Windows Driver Kit in $Kit" }
    return $version
}

function New-DriverPackage([string]$Kit, [string]$Version, [string]$Source,
    [ValidateSet('KivovikDisplay','KivovikHid')][string]$Name) {
    $verify = "$Kit\tools\$Version\x64\InfVerif.exe"
    $catalog = "$Kit\bin\$Version\x86\Inf2Cat.exe"
    $package = Join-Path $PWD 'package'
    Copy-Item -LiteralPath "$Source\$Name.inf" -Destination $package -Force
    & $verify /w "$package\$Name.inf"
    if ($LASTEXITCODE) { throw "$Name INF validation failed." }
    & $catalog "/driver:$package" /os:10_RS5_X64,10_19H1_X64,10_VB_X64,10_CO_X64,10_NI_X64,10_GE_X64
    if ($LASTEXITCODE) { throw "$Name catalog generation failed." }
    Write-Output "Unsigned driver package $package"

    $defines = @()
    if ($Name -eq 'KivovikDisplay') { $defines += '/DKIVOVIK_DISPLAY' }
    & rc.exe /nologo @defines /fo signer.res "$PSScriptRoot\signer.rc"
    if ($LASTEXITCODE) { throw "Embedding the $Name package failed." }
    $flags = @('/nologo','/std:c++latest','/permissive-','/utf-8','/MT','/O2','/W4','/WX','/guard:cf','/EHsc')
    & cl.exe @flags /c "$env:VCToolsInstallDir\modules\std.ixx"
    if ($LASTEXITCODE) { throw 'Signing tool standard library compilation failed.' }
    & cl.exe @flags @defines /DUNICODE /D_UNICODE /reference std.ifc "$PSScriptRoot\signer.cpp" std.obj signer.res `
        ncrypt.lib crypt32.lib ole32.lib /link /guard:cf /DYNAMICBASE /NXCOMPAT /CETCOMPAT "/OUT:$($Name)Sign.exe"
    if ($LASTEXITCODE) { throw "Local $Name signing tool build failed." }
    Write-Output "Local signing tool $PWD\$($Name)Sign.exe"
}
