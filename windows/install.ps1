param(
    [Parameter(Mandatory=$true)]
    [string]$GameDir,
    [switch]$Uninstall,
    [switch]$RemoveConfig,
    [switch]$Force
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
$DllSrc = Join-Path $RepoRoot "version.dll"
$IniSrc = Join-Path $RepoRoot "cutscene_turbo.ini"

if (-not (Test-Path $GameDir)) {
    throw "Game directory not found: $GameDir"
}

$DllDst = Join-Path $GameDir "version.dll"
$MarkerDst = Join-Path $GameDir ".cutscene-turbo-owned"
$IniDst = Join-Path $GameDir "cutscene_turbo.ini"
$StatusDst = Join-Path $GameDir "cutscene_turbo_status.ini"

function Test-OwnedDll {
    if (-not (Test-Path $DllDst)) { return $false }
    if (-not (Test-Path $MarkerDst)) { return $false }
    $expected = (Get-Content -Raw $MarkerDst).Trim().ToLowerInvariant()
    $actual = (Get-FileHash -Algorithm SHA256 $DllDst).Hash.ToLowerInvariant()
    return ($expected -ne "" -and $expected -eq $actual)
}

if ($Uninstall) {
    if (Test-Path $DllDst) {
        if ((Test-OwnedDll) -or $Force) {
            Remove-Item -Force $DllDst
            Write-Host "Removed $DllDst"
        } else {
            throw "Refusing to delete $DllDst because it is not owned by cutscene-turbo (missing or mismatched $MarkerDst). Pass -Force to override."
        }
    }
    foreach ($f in @($MarkerDst, $StatusDst)) {
        if (Test-Path $f) { Remove-Item -Force $f; Write-Host "Removed $f" }
    }
    if ($RemoveConfig -and (Test-Path $IniDst)) {
        Remove-Item -Force $IniDst
        Write-Host "Removed $IniDst"
    } elseif (Test-Path $IniDst) {
        Write-Host "Kept user config $IniDst (pass -RemoveConfig to delete it)"
    }
    exit 0
}

if (-not (Test-Path $DllSrc)) {
    throw "Build version.dll first (missing $DllSrc)."
}

if ((Test-Path $DllDst) -and -not (Test-OwnedDll) -and -not $Force) {
    throw "A foreign version.dll already exists at $DllDst (e.g. Special K, OptiScaler, or game file). Refusing to overwrite; pass -Force to replace it."
}

Copy-Item -Force $DllSrc $DllDst
$hash = (Get-FileHash -Algorithm SHA256 $DllDst).Hash.ToLowerInvariant()
Set-Content -NoNewline -Path $MarkerDst -Value $hash

if (-not (Test-Path $IniDst) -and (Test-Path $IniSrc)) {
    Copy-Item $IniSrc $IniDst
}
Write-Host "Installed cutscene-turbo into $GameDir"
Write-Host "Controls: F1=Toggle, F2=Faster, F3=Slower, F4=1.5x Cutscene Preset"
