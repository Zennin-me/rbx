$ErrorActionPreference = "Stop"

$root = $PSScriptRoot
$bin = Join-Path $root "bin"
$objDir = Join-Path $env:TEMP "bewst.me-build\obj\offset-dumper"
New-Item -ItemType Directory -Force -Path $bin | Out-Null
if (Test-Path $objDir) { Remove-Item $objDir -Recurse -Force }
New-Item -ItemType Directory -Force -Path $objDir | Out-Null

$vcvars = $null
$candidates = @(
    "${env:ProgramFiles}\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat",
    "${env:ProgramFiles}\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat",
    "${env:ProgramFiles}\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat",
    "${env:ProgramFiles}\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"
)
foreach ($c in $candidates) {
    if (Test-Path $c) { $vcvars = $c; break }
}
if (-not $vcvars) {
    $vswhere = "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe"
    if (Test-Path $vswhere) {
        $install = & $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
        if ($install) {
            $cand = Join-Path $install "VC\Auxiliary\Build\vcvars64.bat"
            if (Test-Path $cand) { $vcvars = $cand }
        }
    }
}
if (-not $vcvars) { throw "Visual Studio x64 C++ build tools (vcvars64.bat) not found" }

$bat = @"
@echo off
call "$vcvars" >nul
if errorlevel 1 exit /b 1
cd /d "$root"
if not exist "$bin" mkdir "$bin"

echo [build] rbx_decrypt.exe
cl /nologo /std:c++20 /MD /O2 /W0 /EHsc /I"third_party\unicorn\include" /Fo"$objDir\\" src\decrypt_runtime.cpp /link "third_party\unicorn\lib\unicorn.lib" /OUT:"$bin\rbx_decrypt.exe"
if errorlevel 1 exit /b 11

echo [build] dumper.exe
cl /nologo /std:c++20 /MD /O2 /W3 /EHsc /utf-8 /I"src" /I"third_party\capstone\include" /Fo"$objDir\\" ^
  src\main.cpp src\core\pe.cpp src\core\disasm.cpp src\core\rtti.cpp src\core\process.cpp ^
  src\patch_scanner.cpp src\offset_scanner.cpp src\self_discovery.cpp src\extra_outputs.cpp ^
  /link "third_party\capstone\lib\capstone.lib" psapi.lib version.lib /OUT:"$bin\dumper.exe"
if errorlevel 1 exit /b 12

copy /y "third_party\unicorn\bin\unicorn.dll" "$bin\unicorn.dll" >nul
echo [build] done: $bin\dumper.exe
"@

$batPath = Join-Path $env:TEMP "rbx_offset_dumper_build.bat"
Set-Content -Path $batPath -Value $bat -Encoding ASCII
& cmd.exe /c $batPath
exit $LASTEXITCODE
