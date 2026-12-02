@echo off
rem SPDX-License-Identifier: GPL-3.0-or-later
rem Builds Prepare to Co-op Edition for Dark Souls: Remastered: one x64 dinput8.dll with the Remastered FPS Unlock (the
rem fps-unlock submodule) and the co-op, and the shipped DSR-Coop-FPS-Unlock.ini, in build\dsr\.
rem   build_dsr.bat            diagnostics build (the FPS Unlock's [Diagnostics] tools built in), as the FPS Unlock's own
rem   build_dsr.bat release    without them
rem The co-op's sources are listed in src\dsr\sources.txt; a listed file that does not exist yet is compiled from its
rem stub (src\dsr\coop\stubs\<name>.cpp, src\dsr\stubs\<name>.cpp). The PTDE build (build.bat) is separate.
setlocal EnableDelayedExpansion
cd /d "%~dp0"
if not exist fps-unlock\src\dsr\sources.txt (
    echo The FPS Unlock is missing. Run: git submodule update --init
    exit /b 1
)
if not exist fps-unlock\src\dsr\extension.h (
    echo The FPS Unlock submodule has no src\dsr\extension.h: it must be the remastered-coop branch or later.
    exit /b 1
)
set OUT=build\dsr
set OBJ=build\dsr\obj
for %%d in (%OBJ%\fpsu %OBJ%\coop %OBJ%\hook) do (
    if not exist %%d mkdir %%d
    del /q %%d\*.obj 2>nul
)

set VCVARS="C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvarsall.bat"
set DIAG=
set KIND=diagnostics build
if /i "%~1"=="release" set DIAG=/DFPSU_DIAGNOSTICS=0
if /i "%~1"=="release" set KIND=release build

rem dearxan's library: pinned, SHA-256 checked, fetched once (tools\fetch_dearxan.ps1).
set PSModulePath=
powershell -NoProfile -ExecutionPolicy Bypass -File tools\fetch_dearxan.ps1 -OutDir build\third_party
if errorlevel 1 exit /b 1
set DEARXAN=build\third_party\dearxan-0.5.8\dearxan.lib

rem The FPS Unlock's sources (its own list), and ours with the stubs for what is not ported yet.
set RSP_FPSU=%OBJ%\fpsu.rsp
set RSP_COOP=%OBJ%\coop.rsp
> %RSP_FPSU% (for /f "usebackq eol=# delims=" %%f in ("fps-unlock\src\dsr\sources.txt") do @echo fps-unlock\%%f)
type nul > %RSP_COOP%
set STUBS=
set STUB_COUNT=0
for /f "usebackq eol=# delims=" %%f in ("src\dsr\sources.txt") do (
    if exist "%%f" (
        >> %RSP_COOP% echo %%f
    ) else if exist "%%~dpfstubs\%%~nxf" (
        >> %RSP_COOP% echo %%~dpfstubs\%%~nxf
        set STUBS=!STUBS! %%~nf
        set /a STUB_COUNT+=1
    ) else (
        echo src\dsr\sources.txt: %%f does not exist and has no stub
        exit /b 1
    )
)

rem The commit this build is made from ("+" when the tree has changes), for the log's first co-op line.
set COMMIT=unknown
for /f %%h in ('git rev-parse --short HEAD 2^>nul') do set COMMIT=%%h
git diff --quiet HEAD -- 2>nul || set COMMIT=%COMMIT%+
set VERSION=
for /f "tokens=3 delims= " %%v in ('findstr /c:"#define PREPARE_TO_COOP_VERSION" src\version.h') do set VERSION=%%~v
if "%VERSION%"=="" (
    echo Could not read the version from src\version.h
    exit /b 1
)
> %OBJ%\ptc_build.h echo #define PTC_COMMIT "%COMMIT%"
>> %OBJ%\ptc_build.h echo #define PTC_VERSION_NUMS %VERSION:.=,%,0

set CFLAGS=/nologo /O2 /MT /EHsc /W3 %DIAG%
set ZDEF=/DZYDIS_STATIC_BUILD /DZYCORE_STATIC_BUILD
rem 1. the FPS Unlock, as its own build_dsr.bat compiles it; 2. the co-op (src\dsr ahead of src: config.h, title.h);
rem 3. the hook toolkit and SafetyHook (C++23) and Zydis (C); then one link.
cmd /c "call %VCVARS% x64 >nul && rc /nologo /Isrc /I%OBJ% /Ifps-unlock\src\common /fo %OBJ%\coop.res src\dsr\coop.rc && cl %CFLAGS% /MP /std:c++17 /c /Ifps-unlock\src\common /Ifps-unlock\src\dsr @%RSP_FPSU% /Fo%OBJ%\fpsu\ && cl %CFLAGS% /MP /std:c++17 /c /Ifps-unlock\src\common /Ifps-unlock\src\dsr /Isrc\dsr /Isrc /I%OBJ% /Ithird_party\dearxan\include @%RSP_COOP% /Fo%OBJ%\coop\ && cl %CFLAGS% /MP /std:c++latest /c %ZDEF% /Ithird_party\safetyhook /Ithird_party\zydis src\dsr\coop\hook.cpp third_party\safetyhook\safetyhook.cpp /Fo%OBJ%\hook\ && cl /nologo /O2 /MT /W0 /c %ZDEF% /Ithird_party\zydis third_party\zydis\Zydis.c /Fo%OBJ%\hook\ && link /nologo /DLL /OPT:REF /INCREMENTAL:NO /OUT:%OUT%\dinput8.dll /MAP:%OUT%\dinput8.map %OBJ%\fpsu\*.obj %OBJ%\coop\*.obj %OBJ%\hook\*.obj %OBJ%\coop.res %DEARXAN% kernel32.lib user32.lib gdi32.lib advapi32.lib shell32.lib ole32.lib ntdll.lib dbghelp.lib userenv.lib ws2_32.lib"
if errorlevel 1 exit /b 1

rem PTC-Achievements.exe, the Steam achievements helper the DLL starts (D25): the PTDE helper's source built for x64
rem with PTC_REMASTERED, src\dsr ahead of src (its coop\achievements_ipc.h), and build.bat's flags.
if not exist %OBJ%\helper mkdir %OBJ%\helper
cmd /c "call %VCVARS% x64 >nul && rc /nologo /DPTC_REMASTERED /Isrc /I%OBJ% /fo %OBJ%\helper.res src\helper\helper.rc && cl /nologo /std:c++17 /O2 /MT /EHsc /W3 /DPTC_REMASTERED /Isrc\dsr /Isrc src\helper\ptc_achievements.cpp %OBJ%\helper.res /Fo%OBJ%\helper\ /Fe%OUT%\PTC-Achievements.exe /link /OPT:REF"
if errorlevel 1 exit /b 1

powershell -NoProfile -ExecutionPolicy Bypass -File tools\make_ini_dsr.ps1 -Out %OUT%\DSR-Coop-FPS-Unlock.ini
if errorlevel 1 exit /b 1

echo Built %OUT%\dinput8.dll (%KIND%, commit %COMMIT%), %OUT%\PTC-Achievements.exe and %OUT%\DSR-Coop-FPS-Unlock.ini
if %STUB_COUNT% gtr 0 echo Stubs (%STUB_COUNT%, not ported yet):%STUBS%
