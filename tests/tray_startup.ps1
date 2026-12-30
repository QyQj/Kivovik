$ErrorActionPreference = 'Stop'
$source = Get-Content -Raw -Encoding UTF8 "$PSScriptRoot\..\packaging\windows\Maintenance.ps1"
$function = [scriptblock]::Create($source).Ast.Find({
    param($node)
    $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'Set-LogonStart'
}, $true)
. ([scriptblock]::Create($function.Extent.Text))

$runKey = 'HKCU:\Software\KivovikTest-' + [guid]::NewGuid().ToString('N')
$trayCommand = '"C:\Program Files\Kivovik\Kivovik.exe" --after-sign-in'
try {
    Set-LogonStart $true -CheckOnly
    if (Test-Path -LiteralPath $runKey) { throw 'Preflight created a registry key' }
    Set-LogonStart $true
    if ((Get-Item -LiteralPath $runKey).GetValue('Kivovik') -ne $trayCommand) { throw 'Startup was not enabled' }
    Set-LogonStart $false
    Set-LogonStart $false
    Set-LogonStart $true -CheckOnly
    if ($null -ne (Get-Item -LiteralPath $runKey).GetValue('Kivovik')) { throw 'Expected an absent startup value' }
    Set-LogonStart $true
    if ((Get-Item -LiteralPath $runKey).GetValue('Kivovik') -ne $trayCommand) { throw 'Startup was not restored' }
} finally {
    if (Test-Path -LiteralPath $runKey) { Remove-Item -LiteralPath $runKey }
}
