#Requires -RunAsAdministrator
param(
    [Parameter(Mandatory)][string]$InstallDir,
    [Parameter(Mandatory)][bool]$Enabled
)
$ErrorActionPreference = 'Stop'
$group = 'Kivovik Setup'
$existing = Get-NetFirewallRule -PolicyStore PersistentStore -Name 'Kivovik-Setup-*'
$rules = @(
    @{ Name='Kivovik-Setup-Control'; Program='KivovikService.exe'; Protocol='TCP'; Port='47980' }
    @{ Name='Kivovik-Setup-Stream'; Program='KivovikStream.exe'; Protocol='UDP'; Port='Any' }
)
foreach ($rule in $rules) {
    $owned = $existing | Where-Object { $_.Name -eq $rule.Name -and $_.Group -eq $group }
    if (!$Enabled) {
        if ($owned) { $owned | Remove-NetFirewallRule }
        continue
    }
    $options = @{
        Program = Join-Path $InstallDir $rule.Program
        Protocol = $rule.Protocol
        LocalPort = $rule.Port
        Direction = 'Inbound'
        Action = 'Allow'
        Enabled = 'True'
        Profile = 'Any'
        RemoteAddress = 'Any'
    }
    if ($owned) {
        $owned | Set-NetFirewallRule @options
    } else {
        $label = "Kivovik - $($rule.Program) ($($rule.Protocol))"
        New-NetFirewallRule -PolicyStore PersistentStore -Name $rule.Name -Group $group -DisplayName $label @options | Out-Null
    }
}
