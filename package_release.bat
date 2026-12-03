@echo off
rem SPDX-License-Identifier: GPL-3.0-or-later
rem Makes both release zips (D76: one release, one zip per game):
rem   Prepare-to-Coop-v<version>-PTDE.zip        from a finished build.bat (build\)
rem   Prepare-to-Coop-v<version>-REMASTERED.zip  package_release_dsr.bat, which runs build_dsr.bat release itself
rem   package_release.bat            into build\release
rem   package_release.bat <folder>   into that folder
rem The update check (src\coop\updates.cpp, src\dsr\coop\updates.cpp) looks for exactly these names in the release
rem tagged v<version>.
setlocal
cd /d "%~dp0"
set PSModulePath=
for /f "tokens=3 delims= " %%v in ('findstr /c:"#define PREPARE_TO_COOP_VERSION" src\version.h') do set VERSION=%%~v
if "%VERSION%"=="" (
    echo Could not read the version from src\version.h
    exit /b 1
)
if not exist build\PTC-Achievements.exe (
    echo Run build.bat first.
    exit /b 1
)
set OUTDIR=build\release
if not "%~1"=="" set OUTDIR=%~1
if exist build\release rmdir /s /q build\release
mkdir build\release\files
if not exist "%OUTDIR%" mkdir "%OUTDIR%"
copy /y build\xinput1_3.dll build\release\files >nul
copy /y build\PTC-Achievements.exe build\release\files >nul
copy /y build\PTDE-Coop-FPS-Unlock.ini build\release\files >nul
copy /y build\dxvk_d3d9.dll build\release\files >nul
copy /y README.md build\release\files >nul
copy /y NOTICE.md build\release\files >nul
copy /y LICENSE build\release\files\LICENSE.txt >nul
copy /y fps-unlock\LICENSE build\release\files\FPS-Unlock-LICENSE.txt >nul
copy /y fps-unlock\README.md build\release\files\FPS-Unlock-README.md >nul
copy /y fps-unlock\third_party\dxvk\LICENSE build\release\files\DXVK-LICENSE.txt >nul
powershell -NoProfile -Command "Compress-Archive -Force -Path build\release\files\* -DestinationPath '%OUTDIR%\Prepare-to-Coop-v%VERSION%-PTDE.zip'"
if errorlevel 1 exit /b 1
echo Made %OUTDIR%\Prepare-to-Coop-v%VERSION%-PTDE.zip

call "%~dp0package_release_dsr.bat" "%OUTDIR%"
if errorlevel 1 exit /b 1
