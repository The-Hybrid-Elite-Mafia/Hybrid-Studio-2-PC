@echo off
REM ==========================================================================
REM  Hybrid Studio 2.0 - local Windows build (double-click or run from cmd)
REM  Needs: Visual Studio 2019 16.11+ or 2022+ (C++ build tools), CMake, Git.
REM  Optional: Inno Setup 6 (for the installer step).  install-tools.bat
REM  installs CMake + Inno Setup.
REM  Output log: build-output-*.txt (send this back if anything fails)
REM ==========================================================================
setlocal EnableDelayedExpansion
cd /d "%~dp0"

REM fresh log per run (an old one can be held open by another window)
set "LOG=build-output-%RANDOM%.txt"
echo Log file: %LOG%

REM Freshly installed tools are not on this window's PATH yet: add the standard locations.
where cmake >nul 2>&1
if errorlevel 1 if exist "%ProgramFiles%\CMake\bin\cmake.exe" set "PATH=%ProgramFiles%\CMake\bin;%PATH%"
where cmake >nul 2>&1
if errorlevel 1 (
    echo CMake not found. Run install-tools.bat first.
    pause
    exit /b 1
)

REM ---- locate Visual Studio / Build Tools with the C++ toolset ----
set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VSPATH="
set "VSVER="
if exist "%VSWHERE%" (
    for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSPATH=%%i"
    for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property catalog_productLineVersion`) do set "VSVER=%%i"
)
REM Not registered with the VS installer? Look for the compiler environment script directly.
set "VCVARS="
if not "%VSPATH%"=="" set "VCVARS=%VSPATH%\VC\Auxiliary\Build\vcvars64.bat"
if "%VSPATH%"=="" (
    for %%R in ("%ProgramFiles%" "%ProgramFiles(x86)%") do for %%Y in (2022 2019) do for %%E in (Community Professional Enterprise BuildTools) do (
        if "!VCVARS!"=="" if exist "%%~R\Microsoft Visual Studio\%%Y\%%E\VC\Auxiliary\Build\vcvars64.bat" set "VCVARS=%%~R\Microsoft Visual Studio\%%Y\%%E\VC\Auxiliary\Build\vcvars64.bat"
    )
)
if "%VCVARS%"=="" (
    echo Visual Studio C++ build tools not found. Install "Desktop development with C++".
    pause
    exit /b 1
)

set "BUILD=build"
echo [1/4] Configuring (first run downloads JUCE 8.0.15, takes a few minutes)...
if "%VSPATH%"=="" goto :nmake
set "GEN=Visual Studio 17 2022"
if "%VSVER%"=="2019" set "GEN=Visual Studio 16 2019"
echo   Using %GEN%
if exist "build\CMakeCache.txt" del /q "build\CMakeCache.txt"
if exist "build\CMakeFiles" rmdir /s /q "build\CMakeFiles"
cmake -S . -B build -G "%GEN%" -A x64 > %LOG% 2>&1
if not errorlevel 1 goto :configured
echo   Visual Studio generator failed - using NMake instead.

:nmake
echo   Using NMake with "%VCVARS%" (single-threaded: the first build is slow)
echo ==== NMake build ==== > %LOG%
REM VS 2019 starts a background telemetry process that would inherit (and lock) the log
set "VSCMD_SKIP_SENDTELEMETRY=1"
call "%VCVARS%" >nul 2>&1
where cl >nul 2>&1
if errorlevel 1 (
    echo vcvars64.bat did not set up the compiler. >> %LOG%
    goto :fail
)
set "BUILD=build-nmake"
if exist "build-nmake\CMakeCache.txt" del /q "build-nmake\CMakeCache.txt"
cmake -S . -B build-nmake -G "NMake Makefiles" -DCMAKE_BUILD_TYPE=Release >> %LOG% 2>&1
if errorlevel 1 goto :fail

:configured
echo [2/4] Building Release (10-30 minutes the first time)...
cmake --build %BUILD% --config Release --parallel >> %LOG% 2>&1
if errorlevel 1 goto :fail

echo [3/4] Running unit tests...
"%BUILD%\HEMTests_artefacts\Release\HEMTests.exe" >> %LOG% 2>&1
if errorlevel 1 goto :fail

echo [4/4] Building installer...
set "ISCC=%ProgramFiles(x86)%\Inno Setup 6\ISCC.exe"
if not exist "%ISCC%" set "ISCC=%LOCALAPPDATA%\Programs\Inno Setup 6\ISCC.exe"
if exist "%ISCC%" (
    "%ISCC%" "/DBuildDir=%CD%\%BUILD%\HybridStudio_artefacts\Release" Installer\HEMStudioSuite.iss >> %LOG% 2>&1
    if errorlevel 1 goto :fail
    echo Installer: Installer\Output\
) else (
    echo Inno Setup 6 not found - skipped installer. App is in %BUILD%\HybridStudio_artefacts\Release\
)

if not exist "%BUILD%\HybridStudio_artefacts\Release\*.exe" (
    echo App executable missing after build. >> %LOG%
    goto :fail
)
echo.
echo SUCCESS. Full log: %LOG%
findstr /C:"HEM TEST SUMMARY" %LOG%
pause
exit /b 0

:fail
echo.
echo FAILED. Send %LOG% back for diagnosis. Last lines:
powershell -NoProfile -Command "Get-Content %LOG% -Tail 30"
pause
exit /b 1
