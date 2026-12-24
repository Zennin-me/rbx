param(
    [switch]$CliOnly,
    [switch]$DllOnly,
    [switch]$SkipReader,
    [switch]$SkipGui,
    [switch]$Dev,
    [string]$RobloxVersion = "",
    [switch]$RefreshProfile,
    [switch]$NoProfileSync
)
$ErrorActionPreference = "Stop"
$here = $PSScriptRoot
$bin = Join-Path $here "bin"
$devBin = Join-Path $bin "dev"
$ws = Split-Path $here -Parent
New-Item -ItemType Directory -Force -Path $bin | Out-Null
if ($Dev) { New-Item -ItemType Directory -Force -Path $devBin | Out-Null }

if (-not $NoProfileSync) {
    $sync = Join-Path $here "sync_profile.ps1"
    if (Test-Path $sync) {
        $syncArgs = @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", $sync)
        if ($RobloxVersion) { $syncArgs += @("-Version", $RobloxVersion) }
        if ($RefreshProfile) { $syncArgs += "-RefreshProfile" }
        & powershell @syncArgs
        if ($LASTEXITCODE -ne 0) { throw "profile sync failed" }
    }
}

if (Get-Process RobloxPlayerBeta -ErrorAction SilentlyContinue) {
    Write-Warning "RobloxPlayerBeta.exe is running. Close it before rebuilding executor.dll (otherwise the linker may fail with LNK1104)."
}

if (-not $DllOnly) {
    # -Dev compiles BEWST_DEV into rbx-exec.exe: the licence gate is not linked,
    # so the dev loader never opens a locker or asks for an unlock.
    $cliArgs = if ($Dev) { @('/c', "`"$here\src\build_cli.bat`" dev") } else { @('/c', "`"$here\src\build_cli.bat`"") }
    & cmd.exe @cliArgs
    if ($LASTEXITCODE -ne 0) { throw "CLI build failed" }
    if ($Dev) { Write-Host "[+] built $(Join-Path $devBin 'rbx-exec.exe') (dev loader, gate compiled out)" }
}
if (-not $CliOnly) {
    & cmd.exe /c "`"$here\src\build_dll.bat`""
    if ($LASTEXITCODE -ne 0) { throw "DLL build failed" }
    if ($Dev) { Copy-Item (Join-Path $bin "executor.dll") (Join-Path $devBin "executor.dll") -Force }
}
if (-not $DllOnly -and -not $SkipGui) {
    $guiProject = Join-Path $here "gui\bewst.me.csproj"
    if (Test-Path $guiProject) {
        $guiOut = Join-Path $env:TEMP "bewst.me-gui-publish"
        Remove-Item $guiOut -Recurse -Force -ErrorAction SilentlyContinue
        # The GUI targets net10.0-windows; a machine that only carries an older
        # SDK fails restore with NETSDK1045, so pick a dotnet that has a 10.x SDK.
        $dotnet = "dotnet"
        $candidates = @()
        $onPath = Get-Command dotnet.exe -ErrorAction SilentlyContinue
        if ($onPath) { $candidates += $onPath.Source }
        $candidates += (Join-Path $env:LOCALAPPDATA "dotnet10\dotnet.exe")
        $candidates += (Join-Path $env:ProgramFiles "dotnet\dotnet.exe")
        foreach ($candidate in $candidates) {
            if (-not (Test-Path $candidate)) { continue }
            $sdks = & $candidate --list-sdks 2>$null
            if ($sdks -match '(?m)^\s*10\.') { $dotnet = $candidate; break }
        }
        & $dotnet publish $guiProject -c Release -r win-x64 --self-contained false -o $guiOut -v quiet
        if ($LASTEXITCODE -ne 0) { throw "GUI build failed" }
        Copy-Item (Join-Path $guiOut "bewst.me.exe") (Join-Path $bin "bewst.me.exe") -Force
        if (Test-Path (Join-Path $guiOut "WebView2Loader.dll")) {
            Copy-Item (Join-Path $guiOut "WebView2Loader.dll") (Join-Path $bin "WebView2Loader.dll") -Force
        }
        $webOut = Join-Path $bin "web"
        if (Test-Path (Join-Path $guiOut "web")) {
            Remove-Item $webOut -Recurse -Force -ErrorAction SilentlyContinue
            Copy-Item (Join-Path $guiOut "web") $webOut -Recurse -Force
        } else {
            throw "GUI publish did not produce web assets (web/)."
        }

        Write-Host "[+] built $(Join-Path $bin 'bewst.me.exe') (+ WebView2 UI assets)"
    }
}
if (-not $SkipReader) {
    $readerBuild = Join-Path $ws "violation-reader\build.ps1"
    if (Test-Path $readerBuild) {
        & powershell -NoProfile -ExecutionPolicy Bypass -File $readerBuild
        if ($LASTEXITCODE -ne 0) { throw "violation-reader build failed" }
        Copy-Item (Join-Path $ws "violation-reader\bin\violation-reader.exe") (Join-Path $bin "violation-reader.exe") -Force
    }
}

if ($Dev) {
    # The dev loader is a complete folder so it can be launched without
    # touching the release build in bin\.
    foreach ($file in @("bewst.me.exe", "WebView2Loader.dll", "violation-reader.exe", "executor.dll")) {
        $src = Join-Path $bin $file
        if (Test-Path $src) { Copy-Item $src (Join-Path $devBin $file) -Force }
    }
    if (Test-Path (Join-Path $bin "web")) {
        Remove-Item (Join-Path $devBin "web") -Recurse -Force -ErrorAction SilentlyContinue
        Copy-Item (Join-Path $bin "web") (Join-Path $devBin "web") -Recurse -Force
    }
    Write-Host "[+] dev loader: $devBin (no gate, no locker page)"
}

Write-Host "[+] build complete: $bin"
