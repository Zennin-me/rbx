param(
    [string]$Version = "",
    [switch]$NoDump,
    [switch]$RefreshProfile,
    [switch]$AllowIncompletePatches
)
$ErrorActionPreference = "Stop"
$here = $PSScriptRoot
$repo = Split-Path $here -Parent
$outRoot = Join-Path $repo "offset-dumper\out"
$binDir = Join-Path $repo "offset-dumper\bin"
$includeDir = Join-Path $here "include"
New-Item -ItemType Directory -Force -Path $includeDir | Out-Null

function Test-ProfileComplete([string]$dir) {
    $p = Join-Path $dir "executor_profile.hpp"
    if (-not (Test-Path $p)) { return $false }
    $txt = Get-Content $p -Raw
    return ($txt -notmatch "INCOMPLETE:")
}
function Test-PatchesComplete([string]$dir) {
    $p = Join-Path $dir "patches.hpp"
    if (-not (Test-Path $p)) { return $false }
    $txt = Get-Content $p -Raw
    return ($txt -notmatch "NOT DETECTED")
}
function Get-InstalledVersions {
    $vroot = Join-Path $env:LOCALAPPDATA "Roblox\Versions"
    if (-not (Test-Path $vroot)) { return @() }
    Get-ChildItem $vroot -Directory |
        Where-Object { Test-Path (Join-Path $_.FullName "RobloxPlayerBeta.exe") } |
        ForEach-Object {
            $exe = Join-Path $_.FullName "RobloxPlayerBeta.exe"
            $raw = "0.0.0.0"
            try { $raw = (Get-Item $exe).VersionInfo.FileVersionRaw.ToString() } catch {}
            try { [pscustomobject]@{ Name = $_.Name; Version = [version]$raw; Stamp = $_.LastWriteTime } }
            catch { [pscustomobject]@{ Name = $_.Name; Version = [version]"0.0.0.0"; Stamp = $_.LastWriteTime } }
        } |
        Sort-Object @{ Expression = "Version"; Descending = $true }, @{ Expression = "Stamp"; Descending = $true } |
        ForEach-Object { $_.Name }
}
function Invoke-DumperFor([string]$ver) {
    if ($NoDump) { return }
    $dumper = Join-Path $binDir "dumper.exe"
    if (-not (Test-Path $dumper)) { return }
    $outDir = Join-Path $outRoot $ver
    $dec = Join-Path $outDir "dump\RobloxPlayerBeta.exe.decrypted.exe"
    $dll = Join-Path $env:LOCALAPPDATA "Roblox\Versions\$ver\RobloxPlayerBeta.dll"
    if (Test-Path $dec) {
        # Fast re-scan against the existing decrypted image (adds the new
        # executor-profile fields and detectors without re-running Unicorn).
        $args = @("--decrypted", $dec, "--version", $ver, "--out", $outRoot)
        if (Test-Path $dll) { $args += @("--dll", $dll) }
        & $dumper @args | Out-Host
    } elseif (Test-Path $dll) {
        # No cached decrypted image: run the full live pipeline if possible.
        $proc = Get-Process RobloxPlayerBeta -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($proc) { & $dumper --out $outRoot | Out-Host }
    }
}

$installed = @(Get-InstalledVersions)
$wanted = $Version
if (-not $wanted -and $env:BEWST_ME_ROBLOX_VERSION) { $wanted = $env:BEWST_ME_ROBLOX_VERSION }
$candidates = if ($wanted) { @($wanted) } else { $installed }

# Try the requested/newest versions first; regenerate their dumps if stale.
foreach ($v in $candidates) {
    $dir = Join-Path $outRoot $v
    $profileFile = Join-Path $dir "executor_profile.hpp"
    if ($RefreshProfile -or -not (Test-Path $profileFile)) { Invoke-DumperFor $v }
    if (Test-ProfileComplete $dir -and ((Test-PatchesComplete $dir) -or $AllowIncompletePatches)) {
        $selected = $v
        break
    }
}
if (-not $selected) {
    # Fall back to the newest dumped version that has complete offsets and patches.
    foreach ($d in (Get-ChildItem $outRoot -Directory -ErrorAction SilentlyContinue | Sort-Object LastWriteTime -Descending)) {
        if (Test-ProfileComplete $d.FullName -and ((Test-PatchesComplete $d.FullName) -or $AllowIncompletePatches)) {
            $selected = $d.Name
            break
        }
    }
}
if (-not $selected) {
    # offset-dumper\out is build output and never ships, so a fresh clone has no
    # dump to sync from. The headers in executor\include are the profile the
    # deployed build was compiled against; reuse them and say so rather than
    # failing the whole build.
    $versionFile = Join-Path $includeDir "profile_version.txt"
    if ((Test-ProfileComplete $includeDir) -and (Test-PatchesComplete $includeDir) -and (Test-Path $versionFile)) {
        $selected = (Get-Content $versionFile -Raw).Trim()
        Write-Host "[!] no dump in $outRoot - building against the checked-in profile $selected"
        Write-Host "[!] run offset-dumper\bin\dumper.exe with Roblox running to refresh offsets"
    }
}
if (-not $selected) {
    throw "No complete executor profile found in $outRoot. Run offset-dumper\bin\dumper.exe with Roblox running, then re-run."
}

$selectedDir = Join-Path $outRoot $selected
foreach ($f in @("executor_profile.hpp", "offsets.hpp", "functions.hpp", "structs.hpp", "patches.hpp")) {
    $src = Join-Path $selectedDir $f
    if (Test-Path $src) { Copy-Item $src (Join-Path $includeDir $f) -Force }
}
Set-Content -Path (Join-Path $includeDir "profile_version.txt") -Value $selected -Encoding ASCII

# Keep the C# GUI's displayed target versions in sync with the dumped profile.
$profPath = Join-Path $selectedDir "executor_profile.hpp"
if (Test-Path $profPath) {
    $profText = Get-Content $profPath -Raw
    $folderVer = $selected
    $clientVer = "unknown"
    if ($profText -match 'kVersion\[\]\s*=\s*L"([^"]+)"') { $folderVer = $Matches[1] }
    if ($profText -match 'kRobloxVersion\[\]\s*=\s*L"([^"]+)"') { $clientVer = $Matches[1] }
    $cs = @"
namespace bewst.me;

internal static class GeneratedProfile
{
    public const string RobloxVersion = "$clientVer";
    public const string FolderVersion = "$folderVer";
}
"@
    Set-Content -Path (Join-Path $here "gui\GeneratedProfile.g.cs") -Value $cs -Encoding UTF8
}
Write-Host "[+] executor profile synced from $selected"
