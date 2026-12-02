@echo off
rem SPDX-License-Identifier: GPL-3.0-or-later
rem Builds and runs the offline test of the cross-play translation (src\dsr\coop\crossplay.cpp with
rem CROSSPLAY_OFFLINE: the Translator only, no game) against tests\dsr\crossplay_test.cpp. Exit code 0 when all pass.
setlocal
cd /d "%~dp0..\.."
set OUT=build\dsr\crossplay_test
if not exist %OUT% mkdir %OUT%
set VCVARS="C:\Program Files\Microsoft Visual Studio\2022\Enterprise\VC\Auxiliary\Build\vcvarsall.bat"
cmd /c "call %VCVARS% x64 >nul && cl /nologo /std:c++17 /O2 /MT /EHsc /W4 /WX /DCROSSPLAY_OFFLINE /Isrc\dsr\coop tests\dsr\crossplay_test.cpp src\dsr\coop\crossplay.cpp /Fo%OUT%\ /Fe%OUT%\crossplay_test.exe /link /INCREMENTAL:NO"
if errorlevel 1 exit /b 1
%OUT%\crossplay_test.exe
