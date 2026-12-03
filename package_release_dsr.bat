@echo off
rem SPDX-License-Identifier: GPL-3.0-or-later
rem Makes Prepare-to-Coop-v<version>-REMASTERED.zip (D76), the Remastered twin of package_release.bat, which calls it.
rem   package_release_dsr.bat            into build\release
rem   package_release_dsr.bat <folder>   into that folder
rem It runs build_dsr.bat release first: the FPS Unlock's [Diagnostics] tools compiled out, as in the Remastered FPS
rem Unlock's own release (fps-unlock\package_release.bat), and the shipped INI without its [Diagnostics] section
rem (fps-unlock\tools\release_ini.ps1). This leaves build\dsr\ holding the release build.
rem The zip holds dinput8.dll, PTC-Achievements.exe, DSR-Coop-FPS-Unlock.ini and the same documents as the PTDE zip,
rem with the notices of what the Remastered dinput8.dll has built in (NOTICE.md): dearxan, SafetyHook, Zydis and Zycore.
setlocal
cd /d "%~dp0"
set PSModulePath=
for /f "tokens=3 delims= " %%v in ('findstr /c:"#define PREPARE_TO_COOP_VERSION" src\version.h') do set VERSION=%%~v
if "%VERSION%"=="" (
    echo Could not read the version from src\version.h
    exit /b 1
)
set OUTDIR=build\release
if not "%~1"=="" set OUTDIR=%~1

call "%~dp0build_dsr.bat" release
if errorlevel 1 exit /b 1

set FILES=build\release\files-dsr
if exist %FILES% rmdir /s /q %FILES%
mkdir %FILES%
if not exist "%OUTDIR%" mkdir "%OUTDIR%"
copy /y build\dsr\dinput8.dll %FILES% >nul
copy /y build\dsr\PTC-Achievements.exe %FILES% >nul
powershell -NoProfile -ExecutionPolicy Bypass -File fps-unlock\tools\release_ini.ps1 -In build\dsr\DSR-Coop-FPS-Unlock.ini -Out %FILES%\DSR-Coop-FPS-Unlock.ini
if errorlevel 1 exit /b 1
copy /y README.md %FILES% >nul
copy /y NOTICE.md %FILES% >nul
copy /y LICENSE %FILES%\LICENSE.txt >nul
copy /y fps-unlock\LICENSE %FILES%\FPS-Unlock-LICENSE.txt >nul
copy /y fps-unlock\README.md %FILES%\FPS-Unlock-README.md >nul
copy /y third_party\dearxan\LICENSE-MIT %FILES%\dearxan-LICENSE-MIT.txt >nul
copy /y third_party\dearxan\LICENSE-APACHE %FILES%\dearxan-LICENSE-APACHE.txt >nul
copy /y third_party\safetyhook\LICENSE %FILES%\SafetyHook-LICENSE.txt >nul
copy /y third_party\zydis\LICENSE %FILES%\Zydis-LICENSE.txt >nul
copy /y third_party\zydis\LICENSE-zycore %FILES%\Zycore-LICENSE.txt >nul
powershell -NoProfile -Command "Compress-Archive -Force -Path %FILES%\* -DestinationPath '%OUTDIR%\Prepare-to-Coop-v%VERSION%-REMASTERED.zip'"
if errorlevel 1 exit /b 1
echo Made %OUTDIR%\Prepare-to-Coop-v%VERSION%-REMASTERED.zip (release build)
