$ErrorActionPreference = 'Stop'
$source = Get-Content -Raw -Encoding UTF8 "$PSScriptRoot\..\packaging\windows\Maintenance.ps1"
$function = [scriptblock]::Create($source).Ast.Find({
    param($node)
    $node -is [Management.Automation.Language.FunctionDefinitionAst] -and $node.Name -eq 'Resume-HostService'
}, $true)
. ([scriptblock]::Create($function.Extent.Text))

$service = [pscustomobject]@{ Name = 'KivovikService'; StartMode = 'Auto'; State = 'Stopped'; ProcessId = 42 }
$polls = 0
function Start-Service($Name) {
    if ($Name -ne $service.Name -or $service.StartMode -eq 'Disabled') { throw 'Unexpected service start' }
    $service.State = 'Running'
}
function Get-CimInstance($ClassName, $Filter) { $service }
function Get-NetTCPConnection($State) {
    if ($State -ne 'Listen') { throw 'Expected listening sockets' }
    $script:polls++
    [pscustomobject]@{ LocalPort = 47980; OwningProcess = 43 }
    [pscustomobject]@{ LocalPort = 47981; OwningProcess = 42 }
    if ($script:polls -eq 2) { [pscustomobject]@{ LocalPort = 47980; OwningProcess = 42 } }
}

Resume-HostService @($service)
if ($service.State -ne 'Running' -or $polls -ne 2) { throw 'Expected the service to own TCP 47980' }
$service.StartMode = 'Disabled'
$service.State = 'Stopped'
try {
    Resume-HostService @($service)
    throw 'Disabled service was accepted'
} catch {
    if ($_.Exception.Message -notlike '*禁用*') { throw }
}
