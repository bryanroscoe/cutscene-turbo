param(
    [Parameter(Mandatory=$true)]
    [string]$GameDir,
    [switch]$Uninstall
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
$DllSrc = Join-Path $RepoRoot "version.dll"
$IniSrc = Join-Path $RepoRoot "cutscene_turbo.ini"

if (-not (Test-Path $GameDir)) {
    throw "Game directory not found: $GameDir"
}

$DllDst = Join-Path $GameDir "version.dll"
$IniDst = Join-Path $GameDir "cutscene_turbo.ini"
$StatusDst = Join-Path $GameDir "cutscene_turbo_status.ini"

if ($Uninstall) {
    foreach ($f in @($DllDst, $IniDst, $StatusDst)) {
        if (Test-Path $f) { Remove-Item -Force $f; Write-Host "Removed $f" }
    }
    exit 0
}

if (-not (Test-Path $DllSrc)) {
    throw "Build version.dll first (missing $DllSrc)."
}

Copy-Item -Force $DllSrc $DllDst
if (-not (Test-Path $IniDst) -and (Test-Path $IniSrc)) {
    Copy-Item $IniSrc $IniDst
}
Write-Host "Installed cutscene-turbo into $GameDir"
Write-Host "Controls: F1=Toggle, F2=Faster, F3=Slower, F4=1.5x Cutscene Preset"
