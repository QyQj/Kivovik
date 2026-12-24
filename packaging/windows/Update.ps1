# Launched by the Start menu shortcut without elevation.
$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.Windows.Forms
function Get-Update($Release, [version]$Installed) {
    if ($Release.draft -or $Release.prerelease -or
        $Release.tag_name -cnotmatch '^v(\d+\.\d+\.\d+)$') { throw 'Invalid stable release.' }
    $version = $Matches[1]
    if ([version]$version -le $Installed) { return }
    $file = "Kivovik-$version-windows-x64-setup.exe"
    $url = "https://github.com/QyQj/Kivovik/releases/download/v$version/$file"
    $asset = @($Release.assets | Where-Object { $_.name -ceq $file -and $_.browser_download_url -ceq $url })
    if ($asset.Count -ne 1 -or $asset[0].size -le 0) { throw "Missing $file" }
    return $asset[0]
}
function Test-Package($Item, $Asset, $Tag) {
    return $Item.Length -eq $Asset.size -and $Item.VersionInfo.ProductName.Trim() -eq 'Kivovik' -and
        $Item.VersionInfo.ProductVersion.Trim() -eq $Tag.Substring(1)
}
function Show-Update {
    $title = 'Kivovik'
    $installed = (Get-Item -LiteralPath "$PSScriptRoot\Kivovik.exe").VersionInfo.ProductVersion
    $api = 'https://api.github.com/repos/QyQj/Kivovik/releases/latest'
    $release = Invoke-RestMethod $api -UseBasicParsing -TimeoutSec 30 -Headers @{ 'User-Agent' = "Kivovik/$installed" }
    $asset = Get-Update $release $installed
    if (!$asset) {
        [void][Windows.Forms.MessageBox]::Show("当前版本 $installed 已是最新版。", $title)
        return
    }
    $question = "当前版本 $installed，发现 $($release.tag_name)。请先断开连接并退出托盘程序。下载并打开 GitHub 安装包？"
    if ([Windows.Forms.MessageBox]::Show($question, $title, 'YesNo', 'Question') -ne 'Yes') { return }
    $dir = New-Item -Type Directory -Path (Join-Path ([IO.Path]::GetTempPath()) ([guid]::NewGuid().ToString('N')))
    $file = Join-Path $dir.FullName $asset.name
    try {
        $ProgressPreference = 'SilentlyContinue'
        Invoke-WebRequest $asset.browser_download_url -UseBasicParsing -OutFile $file -TimeoutSec 600
        $item = Get-Item -LiteralPath $file
        if (!(Test-Package $item $asset $release.tag_name)) {
            throw '安装包大小、名称或版本不匹配。'
        }
        Set-Content -LiteralPath $file -Stream Zone.Identifier -Value "[ZoneTransfer]`r`nZoneId=3" -Encoding Ascii
        $setup = Start-Process -FilePath $file -Verb RunAs -Wait -PassThru
        if ($setup.ExitCode -ne 0) { throw "安装未完成 ($($setup.ExitCode))。" }
    } finally {
        if (Test-Path -LiteralPath $file) { Remove-Item -LiteralPath $file -Force }
        [IO.Directory]::Delete($dir.FullName)
    }
}
try { Show-Update }
catch {
    [void][Windows.Forms.MessageBox]::Show($_.Exception.Message, 'Kivovik 更新失败', 'OK', 'Error')
    exit 1
}
