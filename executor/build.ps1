param(
    [switch]$CliOnly,
    [switch]$DllOnly,
    [switch]$SkipReader,
    [switch]$SkipGui,
    [string]$RobloxVersion = "",
    [switch]$RefreshProfile,
    [switch]$NoProfileSync
)
$ErrorActionPreference = "Stop"
$here = $PSScriptRoot
$bin = Join-Path $here "bin"
$ws = Split-Path $here -Parent
New-Item -ItemType Directory -Force -Path $bin | Out-Null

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
    & cmd.exe /c "`"$here\src\build_cli.bat`""
    if ($LASTEXITCODE -ne 0) { throw "CLI build failed" }
}
if (-not $CliOnly) {
    & cmd.exe /c "`"$here\src\build_dll.bat`""
    if ($LASTEXITCODE -ne 0) { throw "DLL build failed" }
}
if (-not $DllOnly -and -not $SkipGui) {
    $guiProject = Join-Path $here "gui\NorthstarGui.csproj"
    if (Test-Path $guiProject) {
        $guiOut = Join-Path $env:TEMP "northstar-gui-publish"
        Remove-Item $guiOut -Recurse -Force -ErrorAction SilentlyContinue
        & dotnet publish $guiProject -c Release -r win-x64 --self-contained false -o $guiOut -v quiet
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
        Remove-Item (Join-Path $bin "NorthstarGui.exe") -Force -ErrorAction SilentlyContinue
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
Write-Host "[+] build complete: $bin"
