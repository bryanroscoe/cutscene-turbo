param(
    [Parameter(Mandatory=$true)]
    [string]$GameDir,
    [ValidateSet("auto", "version", "dwmapi")]
    [string]$Proxy = "auto",
    [switch]$Uninstall,
    [switch]$RemoveConfig,
    [switch]$Force
)

$ErrorActionPreference = "Stop"
$RepoRoot = Split-Path -Parent $PSScriptRoot
$IniSrc = Join-Path $RepoRoot "cutscene_turbo.ini"

if (-not (Test-Path $GameDir)) {
    throw "Game directory not found: $GameDir"
}

$IniDst = Join-Path $GameDir "cutscene_turbo.ini"
$StatusDst = Join-Path $GameDir "cutscene_turbo_status.ini"

function Test-OwnedDll([string]$DllPath, [string]$MarkerPath) {
    if (-not (Test-Path $DllPath)) { return $false }
    if (-not (Test-Path $MarkerPath)) { return $false }
    $expected = (Get-Content -Raw $MarkerPath).Trim().ToLowerInvariant()
    $actual = (Get-FileHash -Algorithm SHA256 $DllPath).Hash.ToLowerInvariant()
    return ($expected -ne "" -and $expected -eq $actual)
}

function Detect-ProxyName([string]$Dir) {
    $exes = Get-ChildItem -Path $Dir -Filter "*.exe" -File | Sort-Object Length -Descending
    foreach ($exe in $exes) {
        try {
            $bytes = [System.IO.File]::ReadAllBytes($exe.FullName)
            if ($bytes.Length -lt 64 -or $bytes[0] -ne 0x4D -or $bytes[1] -ne 0x5A) { continue }
            $peOff = [BitConverter]::ToInt32($bytes, 0x3C)
            if ($peOff -lt 0 -or $peOff + 24 -ge $bytes.Length) { continue }
            if ($bytes[$peOff] -ne 0x50 -or $bytes[$peOff+1] -ne 0x45 -or $bytes[$peOff+2] -ne 0 -or $bytes[$peOff+3] -ne 0) { continue }
            $numSec = [BitConverter]::ToUInt16($bytes, $peOff + 6)
            $optSize = [BitConverter]::ToUInt16($bytes, $peOff + 20)
            $optOff = $peOff + 24
            $magic = [BitConverter]::ToUInt16($bytes, $optOff)
            $ddOff = if ($magic -eq 0x20B) { $optOff + 112 } else { $optOff + 96 }
            $impRva = [BitConverter]::ToUInt32($bytes, $ddOff + 8)
            if ($impRva -eq 0) { continue }

            $secOff = $optOff + $optSize
            $sections = @()
            for ($i = 0; $i -lt $numSec; $i++) {
                $s = $secOff + $i * 40
                $vsize = [BitConverter]::ToUInt32($bytes, $s + 8)
                $vaddr = [BitConverter]::ToUInt32($bytes, $s + 12)
                $rsize = [BitConverter]::ToUInt32($bytes, $s + 16)
                $rptr  = [BitConverter]::ToUInt32($bytes, $s + 20)
                # Use VirtualSize, as the loader does. Godot's embedded data section has a tiny
                # VirtualSize and a huge raw size that would otherwise cover .idata's RVA.
                $span = if ($vsize -ne 0) { $vsize } else { $rsize }
                $sections += ,@($vaddr, $span, $rptr)
            }
            $rvaToOff = {
                param([uint32]$rva)
                foreach ($sec in $sections) {
                    if ($rva -ge $sec[0] -and $rva -lt ($sec[0] + $sec[1])) {
                        return [int]($sec[2] + ($rva - $sec[0]))
                    }
                }
                return -1
            }

            $off = & $rvaToOff $impRva
            if ($off -lt 0) { continue }
            $imports = @{}
            while ($off + 20 -le $bytes.Length) {
                $nameRva = [BitConverter]::ToUInt32($bytes, $off + 12)
                $firstThunk = [BitConverter]::ToUInt32($bytes, $off + 16)
                if ($nameRva -eq 0 -and $firstThunk -eq 0) { break }
                $noff = & $rvaToOff $nameRva
                if ($noff -ge 0) {
                    $end = $noff
                    while ($end -lt $bytes.Length -and $bytes[$end] -ne 0) { $end++ }
                    $dll = [System.Text.Encoding]::ASCII.GetString($bytes, $noff, $end - $noff).ToLowerInvariant()
                    $imports[$dll] = $true
                }
                $off += 20
            }
            if ($imports.ContainsKey("version.dll")) { return "version" }
            if ($imports.ContainsKey("dwmapi.dll"))  { return "dwmapi" }
        } catch {
            continue
        }
    }
    return "version"
}

if ($Uninstall) {
    $legacyMarker = Join-Path $GameDir ".cutscene-turbo-owned"
    foreach ($name in @("version", "dwmapi")) {
        $dllPath = Join-Path $GameDir "$name.dll"
        $markerPath = Join-Path $GameDir ".cutscene-turbo-owned-$name"
        if (Test-Path $dllPath) {
            if ((Test-OwnedDll $dllPath $markerPath) -or (Test-OwnedDll $dllPath $legacyMarker) -or $Force) {
                Remove-Item -Force $dllPath
                Write-Host "Removed $dllPath"
            } elseif ((Test-Path $markerPath) -or (Test-Path $legacyMarker)) {
                throw "Refusing to delete $dllPath because its hash does not match cutscene-turbo's ownership marker. Pass -Force to override."
            }
        }
        if (Test-Path $markerPath) { Remove-Item -Force $markerPath; Write-Host "Removed $markerPath" }
    }
    foreach ($f in @($legacyMarker, $StatusDst)) {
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

$chosen = if ($Proxy -eq "auto") { Detect-ProxyName $GameDir } else { $Proxy }
$DllSrc = Join-Path $RepoRoot "$chosen.dll"
if (-not (Test-Path $DllSrc)) {
    throw "Missing $DllSrc. Download a release bundle or run ./build.sh first."
}

$DllDst = Join-Path $GameDir "$chosen.dll"
$MarkerDst = Join-Path $GameDir ".cutscene-turbo-owned-$chosen"
$LegacyMarker = Join-Path $GameDir ".cutscene-turbo-owned"

if ((Test-Path $DllDst) -and -not (Test-OwnedDll $DllDst $MarkerDst) -and -not (Test-OwnedDll $DllDst $LegacyMarker) -and -not $Force) {
    throw "A foreign $chosen.dll already exists at $DllDst (e.g. Special K, OptiScaler, UE4SS, or game file). Refusing to overwrite; pass -Force to replace it or try -Proxy $(if ($chosen -eq 'version') { 'dwmapi' } else { 'version' })."
}

Copy-Item -Force $DllSrc $DllDst
$hash = (Get-FileHash -Algorithm SHA256 $DllDst).Hash.ToLowerInvariant()
Set-Content -NoNewline -Path $MarkerDst -Value $hash

if (-not (Test-Path $IniDst) -and (Test-Path $IniSrc)) {
    Copy-Item $IniSrc $IniDst
}
Write-Host "Installed cutscene-turbo ($chosen.dll) into $GameDir"
Write-Host "Controls: F1=Toggle Speed, F2=+0.25x, F3=-0.25x, F4=Toggle Audio Speed-Up"
