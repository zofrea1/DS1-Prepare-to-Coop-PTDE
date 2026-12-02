@echo off
rem SPDX-License-Identifier: GPL-3.0-or-later
rem Builds and runs the offline self-test of the Remastered hook toolkit (src\dsr\coop\hook.h): an x64 program that
rem hooks its own functions every way the toolkit can (tests\dsr\hook_selftest.cpp). Exit code 0 when all pass.
setlocal
cd /d "%~dp0..\.."
set OUT=build\dsr\selftest
if not exist %OUT% mkdir %OUT%
set VCVARS="C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvarsall.bat"
set ZDEF=/DZYDIS_STATIC_BUILD /DZYCORE_STATIC_BUILD
cmd /c "call %VCVARS% x64 >nul && cl /nologo /O2 /MT /W0 %ZDEF% /Ithird_party\zydis /c third_party\zydis\Zydis.c /Fo%OUT%\ && cl /nologo /MP /std:c++latest /O2 /MT /EHsc /W3 %ZDEF% /Isrc\dsr\coop /Ithird_party\safetyhook /Ithird_party\zydis /c src\dsr\coop\hook.cpp third_party\safetyhook\safetyhook.cpp /Fo%OUT%\ && cl /nologo /std:c++17 /O2 /MT /EHsc /W3 /Isrc\dsr\coop tests\dsr\hook_selftest.cpp %OUT%\hook.obj %OUT%\safetyhook.obj %OUT%\Zydis.obj /Fo%OUT%\ /Fe%OUT%\hook_selftest.exe /link /INCREMENTAL:NO"
if errorlevel 1 exit /b 1
%OUT%\hook_selftest.exe
