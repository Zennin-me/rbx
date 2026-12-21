@echo off
setlocal
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b %errorlevel%
set ROOT=%~dp0..
pushd "%ROOT%" >nul
set ROOT=%CD%
popd >nul
set SRC=%ROOT%\src\cli
set OBJ=%TEMP%\northstar-build\obj\cli
if exist "%OBJ%" rd /s /q "%OBJ%"
mkdir "%OBJ%" "%ROOT%\bin" >nul 2>nul
cl /nologo /std:c++17 /MD /O2 /EHsc /I"%ROOT%\include" /I"%ROOT%\src" ^
  /Fo"%OBJ%\\" ^
  "%SRC%\main.cpp" "%SRC%\win.cpp" "%SRC%\ipc.cpp" "%SRC%\injector.cpp" "%SRC%\violation_bridge.cpp" ^
  /Fe:"%ROOT%\bin\rbx-exec.exe" /link /OUT:"%ROOT%\bin\rbx-exec.exe" user32.lib shell32.lib
if errorlevel 1 exit /b %errorlevel%
endlocal
