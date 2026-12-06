<#
.SYNOPSIS
Installs the CPDM native messaging host manifests for Chrome, Edge and Firefox.

.PARAMETER ExtensionId
The Chrome/Edge extension ID shown on chrome://extensions after loading the
unpacked extension from extensions/browser/chromium.

.PARAMETER HostPath
Path to cpdm-native-host.exe. Defaults to the RelWithDebInfo build output.
#>
param(
    [Parameter(Mandatory = $true)][string]$ExtensionId,
    [string]$HostPath = (Join-Path $PSScriptRoot "..\..\build\RelWithDebInfo\cpdm-native-host.exe")
)

$ErrorActionPreference = "Stop"

if (-not (Test-Path $HostPath)) {
    throw "native host executable not found: $HostPath (build the cpdm-native-host target first)"
}
$HostPath = (Resolve-Path $HostPath).Path

$manifestDirectory = Join-Path $env:LOCALAPPDATA "CPDM"
New-Item -ItemType Directory -Force -Path $manifestDirectory | Out-Null

$chromeManifestPath = Join-Path $manifestDirectory "com.cpdm.host.chrome.json"
$chromeManifest = [ordered]@{
    name = "com.cpdm.host"
    description = "CPDM native messaging bridge"
    path = $HostPath
    type = "stdio"
    allowed_origins = @("chrome-extension://$ExtensionId/")
}
$chromeManifest | ConvertTo-Json -Depth 5 | Set-Content -Encoding UTF8 $chromeManifestPath

$firefoxManifestPath = Join-Path $manifestDirectory "com.cpdm.host.firefox.json"
$firefoxManifest = [ordered]@{
    name = "com.cpdm.host"
    description = "CPDM native messaging bridge"
    path = $HostPath
    type = "stdio"
    allowed_extensions = @("cpdm@local")
}
$firefoxManifest | ConvertTo-Json -Depth 5 | Set-Content -Encoding UTF8 $firefoxManifestPath

$registryTargets = @(
    @{ Key = "HKCU:\Software\Google\Chrome\NativeMessagingHosts\com.cpdm.host"; Manifest = $chromeManifestPath },
    @{ Key = "HKCU:\Software\Microsoft\Edge\NativeMessagingHosts\com.cpdm.host"; Manifest = $chromeManifestPath },
    @{ Key = "HKCU:\Software\Mozilla\NativeMessagingHosts\com.cpdm.host"; Manifest = $firefoxManifestPath }
)
foreach ($target in $registryTargets) {
    New-Item -Force -Path $target.Key | Out-Null
    Set-ItemProperty -Path $target.Key -Name "(default)" -Value $target.Manifest
}

Write-Host "Installed native messaging host for extension $ExtensionId"
Write-Host "  Chrome/Edge manifest: $chromeManifestPath"
Write-Host "  Firefox manifest:     $firefoxManifestPath"
Write-Host "Restart the browser, then open the CPDM extension options and set the token."
