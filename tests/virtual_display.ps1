$ErrorActionPreference = 'Stop'
# Exercise the same PnP and trust paths with the display class, hardware ID and certificate.
& "$PSScriptRoot\virtual_hid.ps1" -Kind Display
& "$PSScriptRoot\virtual_hid_trust.ps1" -Kind Display
