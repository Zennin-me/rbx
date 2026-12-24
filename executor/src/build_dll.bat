@echo off
setlocal enabledelayedexpansion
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
set SRC=%ROOT%\src\dll
set LUAU=%ROOT%\third_party\luau
set OBJ=%TEMP%\bewst.me-build\obj
set TPOBJ=%OBJ%\third_party
set DLLOBJ=%OBJ%\dll
if exist "%OBJ%" rd /s /q "%OBJ%"
mkdir "%TPOBJ%" "%DLLOBJ%" "%ROOT%\bin" >nul 2>nul

set INCS=/I"%LUAU%\Ast\include" /I"%LUAU%\Ast\src" /I"%LUAU%\Bytecode\include" /I"%LUAU%\Common\include" /I"%LUAU%\Compiler\include" /I"%LUAU%\Compiler\src"

rem Compile bundled Luau compiler/parser sources every build (no prebuilt .obj).
cl /nologo /std:c++17 /MD /O2 /EHsc /MP /c %INCS% /Fo"%TPOBJ%\\" ^
  "%LUAU%\Ast\src\Allocator.cpp" ^
  "%LUAU%\Ast\src\Ast.cpp" ^
  "%LUAU%\Ast\src\Confusables.cpp" ^
  "%LUAU%\Ast\src\Cst.cpp" ^
  "%LUAU%\Ast\src\Lexer.cpp" ^
  "%LUAU%\Ast\src\Location.cpp" ^
  "%LUAU%\Ast\src\Parser.cpp" ^
  "%LUAU%\Ast\src\PrettyPrinter.cpp" ^
  "%LUAU%\Bytecode\src\BytecodeBuilder.cpp" ^
  "%LUAU%\Bytecode\src\BytecodeGraph.cpp" ^
  "%LUAU%\Bytecode\src\Sccp.cpp" ^
  "%LUAU%\Common\src\BytecodeWire.cpp" ^
  "%LUAU%\Common\src\StringUtils.cpp" ^
  "%LUAU%\Common\src\TimeTrace.cpp" ^
  "%LUAU%\Compiler\src\BuiltinFolding.cpp" ^
  "%LUAU%\Compiler\src\Builtins.cpp" ^
  "%LUAU%\Compiler\src\Compiler.cpp" ^
  "%LUAU%\Compiler\src\ConstantFolding.cpp" ^
  "%LUAU%\Compiler\src\CostModel.cpp" ^
  "%LUAU%\Compiler\src\lcode.cpp" ^
  "%LUAU%\Compiler\src\TableShape.cpp" ^
  "%LUAU%\Compiler\src\Types.cpp" ^
  "%LUAU%\Compiler\src\ValueTracking.cpp"
if errorlevel 1 exit /b %errorlevel%

rem Compile executor DLL sources and BLAKE3.
cl /nologo /std:c++17 /MD /O2 /EHsc /MP /c %INCS% ^
  /I"%ROOT%\third_party\blake3" ^
  /I"%ROOT%\third_party\zstd\lib" ^
  /I"%ROOT%\third_party\zstd\lib\common" ^
  /I"%ROOT%\third_party\zstd\lib\decompress" ^
  /DBLAKE3_NO_SSE2 /DBLAKE3_NO_SSE41 /DBLAKE3_NO_AVX2 /DBLAKE3_NO_AVX512 ^
  /DZSTD_DISABLE_ASM /DZSTD_LEGACY_SUPPORT=0 /DXXH_NAMESPACE=ZSTD_ ^
  /Fo"%DLLOBJ%\\" ^
  "%ROOT%\third_party\blake3\blake3.c" ^
  "%ROOT%\third_party\blake3\blake3_dispatch.c" ^
  "%ROOT%\third_party\blake3\blake3_portable.c" ^
  "%ROOT%\third_party\zstd\lib\common\debug.c" ^
  "%ROOT%\third_party\zstd\lib\common\entropy_common.c" ^
  "%ROOT%\third_party\zstd\lib\common\error_private.c" ^
  "%ROOT%\third_party\zstd\lib\common\fse_decompress.c" ^
  "%ROOT%\third_party\zstd\lib\common\xxhash.c" ^
  "%ROOT%\third_party\zstd\lib\common\zstd_common.c" ^
  "%ROOT%\third_party\zstd\lib\decompress\huf_decompress.c" ^
  "%ROOT%\third_party\zstd\lib\decompress\zstd_ddict.c" ^
  "%ROOT%\third_party\zstd\lib\decompress\zstd_decompress.c" ^
  "%ROOT%\third_party\zstd\lib\decompress\zstd_decompress_block.c" ^
  "%SRC%\main.cpp" ^
  "%SRC%\logging\logging.cpp" ^
  "%SRC%\vm\lua.cpp" ^
  "%SRC%\bytecode\signer.cpp" ^
  "%SRC%\bytecode\compiler.cpp" ^
  "%SRC%\vm\closures.cpp" ^
  "%SRC%\crypto\crypto.cpp" ^
  "%SRC%\filesystem\filesystem.cpp" ^
  "%SRC%\vm\call_helpers.cpp" ^
  "%SRC%\roblox\roblox.cpp" ^
  "%SRC%\roblox\reflection.cpp" ^
  "%SRC%\scripting\debug_api.cpp" ^
  "%SRC%\roblox\instance_api.cpp" ^
  "%SRC%\roblox\signals_api.cpp" ^
  "%SRC%\roblox\drawing_overlay.cpp" ^
  "%SRC%\roblox\drawing_api.cpp" ^
  "%SRC%\scripting\core_api.cpp" ^
  "%SRC%\filesystem\fs_api.cpp" ^
  "%SRC%\crypto\crypto_api.cpp" ^
  "%SRC%\lifecycle\system_api.cpp" ^
  "%SRC%\lifecycle\fflag_api.cpp" ^
  "%SRC%\networking\raknet_api.cpp" ^
  "%SRC%\networking\http_api.cpp" ^
  "%SRC%\scripting\decompiler.cpp" ^
  "%SRC%\scripting\script_api.cpp" ^
  "%SRC%\vm\registry.cpp" ^
  "%SRC%\lifecycle\state.cpp" ^
  "%SRC%\lifecycle\environment.cpp" ^
  "%SRC%\scripting\script_runner.cpp" ^
  "%SRC%\lifecycle\main_thread.cpp" ^
  "%SRC%\lifecycle\runtime.cpp"
if errorlevel 1 exit /b %errorlevel%

set TPOBJS=
for %%f in ("%TPOBJ%\*.obj") do set TPOBJS=!TPOBJS! "%%~f"
set DLLOBJS=
for %%f in ("%DLLOBJ%\*.obj") do set DLLOBJS=!DLLOBJS! "%%~f"

cl /nologo /LD %TPOBJS% %DLLOBJS% /link /OUT:"%ROOT%\bin\executor.dll" /IMPLIB:"%ROOT%\bin\executor.lib" user32.lib shell32.lib bcrypt.lib winhttp.lib advapi32.lib
if errorlevel 1 exit /b %errorlevel%
endlocal
