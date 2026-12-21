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
$inc = Join-Path (Split-Path $PSScriptRoot -Parent) "offset-dumper\out\version-43c2aca1168645f1"
$objDir = Join-Path $env:TEMP "northstar-build\obj"
New-Item -ItemType Directory -Force -Path $objDir | Out-Null
$obj = Join-Path $objDir "violation_reader.obj"
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null
$outExe = Join-Path $OutDir "violation-reader.exe"
$cmd = "call `"$vcvars`" >nul && cl /nologo /std:c++17 /O2 /EHsc /MD /I`"$inc`" `"$src`" /Fo:`"$obj`" /Fe:`"$outExe`" shell32.lib version.lib advapi32.lib"
& cmd.exe /c $cmd
if ($LASTEXITCODE -ne 0) { throw "build failed ($LASTEXITCODE)" }
Write-Host "[+] built $outExe"


