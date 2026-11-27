@echo off
rem SPDX-License-Identifier: GPL-3.0-or-later
rem Builds Prepare to Co-op Edition: one xinput1_3.dll with the DS1 PTDE FPS Unlock (the fps-unlock submodule)
rem and the co-op, PTC-Achievements.exe (Dark Souls' Steam achievements helper the DLL starts), the shipped
rem PTDE-Coop-FPS-Unlock.ini, and DXVK's dxvk_d3d9.dll (the FPS Unlock's optional DXVK).
setlocal
cd /d "%~dp0"
if not exist fps-unlock\src\ptde\sources.txt (
    echo The FPS Unlock is missing. Run: git submodule update --init
    exit /b 1
)
if not exist build\obj mkdir build\obj
if not exist build\obj\helper mkdir build\obj\helper

set VCVARS="C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvarsall.bat"

rem The FPS Unlock's sources (its own list, so new files there need nothing here), then ours. Ours replace its
rem extension_none.cpp with src\extension.cpp.
set RSP=build\sources.rsp
> %RSP% (for /f "usebackq eol=# delims=" %%f in ("fps-unlock\src\ptde\sources.txt") do @echo fps-unlock\%%f)
>> %RSP% (for /f "usebackq eol=# delims=" %%f in ("src\sources.txt") do @echo %%f)

rem The commit this build is made from ("+" when the tree has changes), for the log's first co-op line.
set COMMIT=unknown
for /f %%h in ('git rev-parse --short HEAD 2^>nul') do set COMMIT=%%h
git diff --quiet HEAD -- 2>nul || set COMMIT=%COMMIT%+
rem The version (src\version.h) as the version resources' numbers: 2.7.1 -> 2,7,1,0.
set VERSION=
for /f "tokens=3 delims= " %%v in ('findstr /c:"#define PREPARE_TO_COOP_VERSION" src\version.h') do set VERSION=%%~v
if "%VERSION%"=="" (
    echo Could not read the version from src\version.h
    exit /b 1
)
> build\obj\ptc_build.h echo #define PTC_COMMIT "%COMMIT%"
>> build\obj\ptc_build.h echo #define PTC_VERSION_NUMS %VERSION:.=,%,0

cmd /c "call %VCVARS% x86 && rc /nologo /Isrc /Ibuild\obj /fo build\obj\coop.res src\coop.rc && cl /nologo /MP /std:c++17 /O2 /MT /EHsc /W3 /LD /Ifps-unlock\src\common /Ifps-unlock\src\ptde /Ifps-unlock\third_party\vulkan\include /Isrc /Ibuild\obj @%RSP% build\obj\coop.res /Fobuild\obj\ /Febuild\xinput1_3.dll /link /DEF:fps-unlock\src\ptde\xinput1_3.def /OPT:REF /MAP:build\xinput1_3.map"
if errorlevel 1 exit /b 1
cmd /c "call %VCVARS% x86 && rc /nologo /Isrc /Ibuild\obj /fo build\obj\helper.res src\helper\helper.rc && cl /nologo /std:c++17 /O2 /MT /EHsc /W3 /Isrc src\helper\ptc_achievements.cpp build\obj\helper.res /Fobuild\obj\helper\ /Febuild\PTC-Achievements.exe /link /OPT:REF"
if errorlevel 1 exit /b 1

set PSModulePath=
powershell -NoProfile -ExecutionPolicy Bypass -File tools\make_ini.ps1 -Out build\PTDE-Coop-FPS-Unlock.ini
if errorlevel 1 exit /b 1
rem DXVK 3.1.1's 32-bit d3d9.dll, pinned and SHA-256 checked by the FPS Unlock's script.
powershell -NoProfile -ExecutionPolicy Bypass -File fps-unlock\tools\fetch_dxvk.ps1 -OutDir build
if errorlevel 1 exit /b 1

echo Built build\xinput1_3.dll, build\PTC-Achievements.exe, build\PTDE-Coop-FPS-Unlock.ini and build\dxvk_d3d9.dll
