@echo off
setlocal EnableExtensions
set ROOT=%~dp0..\..
for %%I in ("%ROOT%") do set ROOT=%%~fI
set OUT=%ROOT%\build\plugin_gui_test
rem PLUGIN_GUI_TEST_OUT: another output folder, so that two runs at once do not share one
if defined PLUGIN_GUI_TEST_OUT set OUT=%PLUGIN_GUI_TEST_OUT%
if not exist "%OUT%" mkdir "%OUT%"
if not exist "%OUT%\obj" mkdir "%OUT%\obj"
if not exist "%OUT%\plugins" mkdir "%OUT%\plugins"
if not exist "%OUT%\tmp" mkdir "%OUT%\tmp"
set TEMP=%OUT%\tmp
set TMP=%OUT%\tmp
set VS=C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools
if not exist "%VS%\VC\Auxiliary\Build\vcvars64.bat" set VS=C:\Program Files\Microsoft Visual Studio\2022\Community
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if errorlevel 1 (echo vcvars64 failed & exit /b 1)
set CL_OPT=/nologo /std:c++17 /O2 /EHsc /W3 /utf-8 /D_CRT_SECURE_NO_WARNINGS

echo === GUI ABI: C ===
cl %CL_OPT% /TC /Fo:"%OUT%\obj\gui_abi_c.obj" /Fe:"%OUT%\gui_abi_c.exe" "%ROOT%\tools\rectest\test_swplugin_gui_abi.c"
if errorlevel 1 exit /b 1
"%OUT%\gui_abi_c.exe"
if errorlevel 1 exit /b 1

echo === GUI ABI: C++ ===
cl %CL_OPT% /TP /Fo:"%OUT%\obj\gui_abi_cpp.obj" /Fe:"%OUT%\gui_abi_cpp.exe" "%ROOT%\tools\rectest\test_swplugin_gui_abi.c"
if errorlevel 1 exit /b 1
"%OUT%\gui_abi_cpp.exe"
if errorlevel 1 exit /b 1

echo === GUI message loop ===
cl %CL_OPT% /Fo:"%OUT%\obj\test_gui_dispatch.obj" /Fe:"%OUT%\test_gui_dispatch.exe" "%ROOT%\tools\rectest\test_gui_dispatch.cpp" user32.lib
if errorlevel 1 exit /b 1
"%OUT%\test_gui_dispatch.exe"
if errorlevel 1 exit /b 1

echo === GUI fixture DLLs ===
for %%F in (fixture mismatch_id mismatch_version mismatch_minor newer_patch patch_changed_table bad_abi no_gui bad_id_upper bad_id_path) do (call :fixture %%F || exit /b 1)

echo === Plugin GUI host ===
cl %CL_OPT% /Fo:"%OUT%\obj\test_plugin_gui_host.obj" /Fe:"%OUT%\test_plugin_gui_host.exe" "%ROOT%\tools\rectest\test_plugin_gui_host.cpp" /link kernel32.lib user32.lib advapi32.lib ole32.lib ws2_32.lib
if errorlevel 1 exit /b 1
"%OUT%\test_plugin_gui_host.exe" "%OUT%\plugins" "%OUT%\fixture-trace.txt"
if errorlevel 1 exit /b 1
exit /b 0

:fixture
set NAME=%1
set DEFINES=/DSWPLUGIN_GUI_BUILD_DLL
if "%NAME%"=="no_gui" set DEFINES=/DTEST_MISSING_GUI
if "%NAME%"=="fixture" set DEFINES=%DEFINES% /DTEST_GUI_VARIANT=0
if "%NAME%"=="mismatch_id" set DEFINES=%DEFINES% /DTEST_GUI_VARIANT=1
if "%NAME%"=="mismatch_version" set DEFINES=%DEFINES% /DTEST_GUI_VARIANT=2
if "%NAME%"=="mismatch_minor" set DEFINES=%DEFINES% /DTEST_FIX_MINOR=3u
if "%NAME%"=="newer_patch" set DEFINES=%DEFINES% /DTEST_FIX_PATCH=4u
if "%NAME%"=="patch_changed_table" set DEFINES=%DEFINES% /DTEST_FIX_PATCH=4u /DTEST_FIX_LEVEL_DEFAULT=7
if "%NAME%"=="bad_abi" set DEFINES=%DEFINES% /DTEST_GUI_VARIANT=3
if "%NAME%"=="bad_id_upper" set DEFINES=%DEFINES% /DTEST_GUI_VARIANT=4 /DTEST_PLUGIN_ID=\"Upperid\"
if "%NAME%"=="bad_id_path" set DEFINES=%DEFINES% /DTEST_GUI_VARIANT=5 /DTEST_PLUGIN_ID=\"..\\x\"
set FIXTURE_DEFINES=%DEFINES%
call "%ROOT%\tools\rectest\build_fixture.bat" %NAME% test_plugin_gui_fixture "%OUT%\plugins"
exit /b %ERRORLEVEL%
