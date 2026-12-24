@echo off
setlocal
set VCVARS=
for %%p in (
  "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat"
  "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
  "C:\Program Files\Microsoft Visual Studio\2022\Professional\VC\Auxiliary\Build\vcvars64.bat"
  "C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvars64.bat"
  "C:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
) do if not defined VCVARS if exist %%p set "VCVARS=%%~p"
if not defined VCVARS (
  echo [-] vcvars64.bat not found under Program Files\Microsoft Visual Studio
  exit /b 1
)
call "%VCVARS%" >nul
if errorlevel 1 exit /b %errorlevel%
set ROOT=%~dp0..
pushd "%ROOT%" >nul
set ROOT=%CD%
popd >nul

set SRC=%ROOT%\src\cli
set OBJ=%TEMP%\bewst.me-build\obj\cli
if exist "%OBJ%" rd /s /q "%OBJ%"
mkdir "%OBJ%" >nul 2>nul

rem "dev" builds the dev loader: BEWST_DEV compiles the gate out entirely and
rem the licence sources and the locker resource are not linked at all, so the
rem dev binary has no unlock page and no locker URL in it. Output: bin\dev.
set AUTHFLAGS=
set AUTHSRC="%ROOT%\auth\LicenseGate.cpp" "%ROOT%\auth\LicenseFlow.cpp"
set AUTHRES="%OBJ%\lootlabs.res"
set OUTDIR=%ROOT%\bin
if /i "%~1"=="dev" goto devcfg

rc /nologo /fo"%OBJ%\lootlabs.res" "%ROOT%\auth\res\lootlabs.rc"
if errorlevel 1 exit /b %errorlevel%
goto build

:devcfg
set AUTHFLAGS=/DBEWST_DEV
set AUTHSRC=
set AUTHRES=
set OUTDIR=%ROOT%\bin\dev

:build
mkdir "%OUTDIR%" >nul 2>nul
cl /nologo /std:c++17 /MD /O2 /EHsc %AUTHFLAGS% /I"%ROOT%" /I"%ROOT%\include" /I"%ROOT%\src" ^
  /Fo"%OBJ%\\" ^
  "%SRC%\main.cpp" "%SRC%\win.cpp" "%SRC%\ipc.cpp" "%SRC%\injector.cpp" "%SRC%\violation_bridge.cpp" ^
  "%SRC%\auth_cli.cpp" %AUTHSRC% ^
  /Fe:"%OUTDIR%\rbx-exec.exe" /link /OUT:"%OUTDIR%\rbx-exec.exe" %AUTHRES% ^
  user32.lib shell32.lib winhttp.lib bcrypt.lib advapi32.lib ole32.lib WindowsApp.lib
if errorlevel 1 exit /b %errorlevel%
endlocal
