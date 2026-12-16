@echo off
setlocal enabledelayedexpansion

set "CFG=Release"
set "DO_CLEAN=0"
set "DO_TEST=0"

:parse_args
if "%~1"=="" goto args_done
if /i "%~1"=="Debug" set "CFG=Debug"
if /i "%~1"=="Release" set "CFG=Release"
if /i "%~1"=="clean" set "DO_CLEAN=1"
if /i "%~1"=="test" set "DO_TEST=1"
shift
goto parse_args
:args_done

if "%DO_CLEAN%"=="1" (
  if exist build rmdir /s /q build
  if exist dist rmdir /s /q dist
  echo CLEAN OK
)

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
if not exist "%VSWHERE%" (
  echo [ERROR] vswhere.exe not found. Please install Visual Studio Build Tools.
  exit /b 1
)

for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do (
  set "VSINSTALL=%%i"
)
if not defined VSINSTALL (
  echo [ERROR] Visual Studio C++ x64 toolchain not found.
  exit /b 1
)

call "%VSINSTALL%\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 (
  echo [ERROR] Failed to initialize vcvars64.bat
  exit /b 1
)

set "OBJ_DIR=build\%CFG%"
set "OUT_DIR=dist\%CFG%"
if not exist "%OBJ_DIR%" mkdir "%OBJ_DIR%"
if not exist "%OUT_DIR%" mkdir "%OUT_DIR%"
if not exist "reports" mkdir "reports"

if /i "%CFG%"=="Debug" (
  set "OPT_FLAGS=/Od /Zi /D_DEBUG /MDd"
  set "LINK_DBG=/DEBUG"
) else (
  set "OPT_FLAGS=/O2 /DNDEBUG /MD"
  set "LINK_DBG="
)

cl /nologo /std:c++17 %OPT_FLAGS% /EHsc /utf-8 /DUNICODE /D_UNICODE /W3 /c /arch:AVX2 ^
  src\mem_kernels_avx2.cpp /Fo:"%OBJ_DIR%\mem_kernels_avx2.obj"
if errorlevel 1 exit /b 1

cl /nologo /std:c++17 %OPT_FLAGS% /EHsc /utf-8 /DUNICODE /D_UNICODE /W3 /c ^
  src\main.cpp ^
  src\privilege_awe.cpp ^
  src\hw_info.cpp ^
  src\mem_kernels.cpp ^
  src\test_engine.cpp ^
  src\report_html.cpp ^
  src\cli.cpp ^
  src\gui.cpp ^
  /Fo:"%OBJ_DIR%\\"
if errorlevel 1 exit /b 1

rc /nologo /fo "%OBJ_DIR%\resource.res" src\resource.rc
if errorlevel 1 exit /b 1

link /nologo /SUBSYSTEM:WINDOWS %LINK_DBG% ^
  "%OBJ_DIR%\main.obj" ^
  "%OBJ_DIR%\privilege_awe.obj" ^
  "%OBJ_DIR%\hw_info.obj" ^
  "%OBJ_DIR%\mem_kernels.obj" ^
  "%OBJ_DIR%\mem_kernels_avx2.obj" ^
  "%OBJ_DIR%\test_engine.obj" ^
  "%OBJ_DIR%\report_html.obj" ^
  "%OBJ_DIR%\cli.obj" ^
  "%OBJ_DIR%\gui.obj" ^
  "%OBJ_DIR%\resource.res" ^
  user32.lib gdi32.lib gdiplus.lib comctl32.lib advapi32.lib shell32.lib wevtapi.lib ^
  /OUT:"%OUT_DIR%\RamTestOpen.exe"
if errorlevel 1 exit /b 1

echo BUILD OK (%CFG%): %OUT_DIR%\RamTestOpen.exe

if "%DO_TEST%"=="1" (
  cl /nologo /std:c++17 %OPT_FLAGS% /EHsc /utf-8 /DUNICODE /D_UNICODE /W3 /c ^
    tests\test_main.cpp /Fo:"%OBJ_DIR%\test_main.obj"
  if errorlevel 1 exit /b 1

  link /nologo /SUBSYSTEM:CONSOLE %LINK_DBG% ^
    "%OBJ_DIR%\test_main.obj" ^
    "%OBJ_DIR%\privilege_awe.obj" ^
    "%OBJ_DIR%\hw_info.obj" ^
    "%OBJ_DIR%\mem_kernels.obj" ^
    "%OBJ_DIR%\mem_kernels_avx2.obj" ^
    "%OBJ_DIR%\test_engine.obj" ^
    "%OBJ_DIR%\report_html.obj" ^
    advapi32.lib wevtapi.lib ^
    /OUT:"%OUT_DIR%\ramtest_tests.exe"
  if errorlevel 1 exit /b 1

  "%OUT_DIR%\ramtest_tests.exe"
  if errorlevel 1 exit /b 1
)
