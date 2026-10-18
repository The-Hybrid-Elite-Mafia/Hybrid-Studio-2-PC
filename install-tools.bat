@echo off
REM Hybrid Studio 2.0 - installs the build tools with winget (official packages).
REM Windows will ask for administrator approval for each one.
echo [1/2] Installing CMake...
winget install --id Kitware.CMake -e --accept-source-agreements --accept-package-agreements
echo.
echo [2/2] Installing Inno Setup 6...
winget install --id JRSoftware.InnoSetup -e --accept-source-agreements --accept-package-agreements
echo.
echo Done. Now run build.bat.
pause
