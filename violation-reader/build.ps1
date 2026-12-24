param(
    [string]$OutDir = (Join-Path $PSScriptRoot "bin")
)
$ErrorActionPreference = "Stop"
$vcvars = "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
if (-not (Test-Path $vcvars)) {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $inst = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($inst) { $vcvars = Join-Path $inst "VC\Auxiliary\Build\vcvars64.bat" }
    }
}
if (-not (Test-Path $vcvars)) { throw "Visual Studio vcvars64.bat not found" }
$src = Join-Path $PSScriptRoot "src\violation_reader.cpp"
$repo = Split-Path $PSScriptRoot -Parent
$dumpRoot = Join-Path $repo "offset-dumper\out"
# patches.hpp comes from a dumper run when one exists; on a fresh clone the
# headers synced into executor\include are the ones the DLL was built against.
$versionFile = Join-Path $repo "executor\include\profile_version.txt"
$inc = $null
$candidates = @()
if (Test-Path $versionFile) {
    $profileVersion = (Get-Content $versionFile -Raw).Trim()
    if ($profileVersion) { $candidates += (Join-Path $dumpRoot $profileVersion) }
}
$candidates += (Join-Path $dumpRoot "version-43c2aca1168645f1")
$candidates += (Join-Path $repo "executor\include")
foreach ($candidate in $candidates) {
    if ((Test-Path (Join-Path $candidate "patches.hpp")) -and (Test-Path (Join-Path $candidate "executor_profile.hpp"))) { $inc = $candidate; break }
}
if (-not $inc) { throw "patches.hpp + executor_profile.hpp not found in offset-dumper\out or executor\include" }
$objDir = Join-Path $env:TEMP "bewst.me-build\obj"
New-Item -ItemType Directory -Force -Path $objDir | Out-Null
$obj = Join-Path $objDir "violation_reader.obj"
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$outExe = Join-Path $OutDir "violation-reader.exe"
$cmd = "call `"$vcvars`" >nul && cl /nologo /std:c++17 /O2 /EHsc /MD /I`"$inc`" `"$src`" /Fo:`"$obj`" /Fe:`"$outExe`" shell32.lib version.lib advapi32.lib"
& cmd.exe /c $cmd
if ($LASTEXITCODE -ne 0) { throw "build failed ($LASTEXITCODE)" }
Write-Host "[+] built $outExe"


