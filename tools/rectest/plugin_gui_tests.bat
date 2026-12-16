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

echo === WebMap GUI state logic and screen ===
cl %CL_OPT% /DSWPLUGIN_BUILD_DLL /DSWPLUGIN_GUI_BUILD_DLL /c /Fo:"%OUT%\obj\webmap_gui_screen.obj" "%ROOT%\plugins\webmap\webmap_gui.cpp"
if errorlevel 1 exit /b 1
cl %CL_OPT% /Fo:"%OUT%\obj\test_webmap_gui.obj" /Fe:"%OUT%\test_webmap_gui.exe" "%ROOT%\tools\rectest\test_webmap_gui.cpp" "%OUT%\obj\webmap_gui_screen.obj" /link user32.lib gdi32.lib comctl32.lib
if errorlevel 1 exit /b 1
"%OUT%\test_webmap_gui.exe"
if errorlevel 1 exit /b 1

echo === FakeMissile GUI DLL ===
cl %CL_OPT% /DSWPLUGIN_BUILD_DLL /DSWPLUGIN_GUI_BUILD_DLL /c /Fo:"%OUT%\obj\fakemissile.obj" "%ROOT%\plugins\fakemissile\fakemissile.cpp"
if errorlevel 1 exit /b 1
cl %CL_OPT% /DSWPLUGIN_GUI_BUILD_DLL /c /Fo:"%OUT%\obj\fakemissile_gui.obj" "%ROOT%\plugins\fakemissile\fakemissile_gui.cpp"
if errorlevel 1 exit /b 1
link /NOLOGO /DLL /OUT:"%OUT%\plugins\fakemissile.dll" /IMPLIB:"%OUT%\obj\fakemissile.lib" "%OUT%\obj\fakemissile.obj" "%OUT%\obj\fakemissile_gui.obj" kernel32.lib user32.lib gdi32.lib comctl32.lib
if errorlevel 1 exit /b 1

echo === FakeMissile GUI state and HWND layout ===
cl %CL_OPT% /Fo:"%OUT%\obj\test_fakemissile_gui.obj" /Fe:"%OUT%\test_fakemissile_gui.exe" "%ROOT%\tools\rectest\test_fakemissile_gui.cpp" /link kernel32.lib user32.lib gdi32.lib comctl32.lib
if errorlevel 1 exit /b 1
"%OUT%\test_fakemissile_gui.exe" "%OUT%\plugins\fakemissile.dll"
if errorlevel 1 exit /b 1

echo === GUI message loop ===
cl %CL_OPT% /Fo:"%OUT%\obj\test_gui_dispatch.obj" /Fe:"%OUT%\test_gui_dispatch.exe" "%ROOT%\tools\rectest\test_gui_dispatch.cpp" user32.lib
if errorlevel 1 exit /b 1
"%OUT%\test_gui_dispatch.exe"
if errorlevel 1 exit /b 1

echo === GUI fixture DLLs ===
cl %CL_OPT% /DSWPLUGIN_BUILD_DLL /DSWPLUGIN_GUI_BUILD_DLL /DTEST_GUI_VARIANT=0 /c /Fo:"%OUT%\obj\fixture.obj" "%ROOT%\tools\rectest\test_plugin_gui_fixture.cpp"
if errorlevel 1 exit /b 1
link /NOLOGO /DLL /OUT:"%OUT%\plugins\fixture.dll" /IMPLIB:"%OUT%\obj\fixture.lib" "%OUT%\obj\fixture.obj" kernel32.lib user32.lib
if errorlevel 1 exit /b 1
cl %CL_OPT% /DSWPLUGIN_BUILD_DLL /DSWPLUGIN_GUI_BUILD_DLL /DTEST_GUI_VARIANT=1 /c /Fo:"%OUT%\obj\mismatch_id.obj" "%ROOT%\tools\rectest\test_plugin_gui_fixture.cpp"
if errorlevel 1 exit /b 1
link /NOLOGO /DLL /OUT:"%OUT%\plugins\mismatch_id.dll" /IMPLIB:"%OUT%\obj\mismatch_id.lib" "%OUT%\obj\mismatch_id.obj" kernel32.lib user32.lib
if errorlevel 1 exit /b 1
cl %CL_OPT% /DSWPLUGIN_BUILD_DLL /DSWPLUGIN_GUI_BUILD_DLL /DTEST_GUI_VARIANT=2 /c /Fo:"%OUT%\obj\mismatch_version.obj" "%ROOT%\tools\rectest\test_plugin_gui_fixture.cpp"
if errorlevel 1 exit /b 1
link /NOLOGO /DLL /OUT:"%OUT%\plugins\mismatch_version.dll" /IMPLIB:"%OUT%\obj\mismatch_version.lib" "%OUT%\obj\mismatch_version.obj" kernel32.lib user32.lib
if errorlevel 1 exit /b 1
cl %CL_OPT% /DSWPLUGIN_BUILD_DLL /DSWPLUGIN_GUI_BUILD_DLL /DTEST_GUI_VARIANT=3 /c /Fo:"%OUT%\obj\bad_abi.obj" "%ROOT%\tools\rectest\test_plugin_gui_fixture.cpp"
if errorlevel 1 exit /b 1
link /NOLOGO /DLL /OUT:"%OUT%\plugins\bad_abi.dll" /IMPLIB:"%OUT%\obj\bad_abi.lib" "%OUT%\obj\bad_abi.obj" kernel32.lib user32.lib
if errorlevel 1 exit /b 1
cl %CL_OPT% /DSWPLUGIN_BUILD_DLL /DTEST_MISSING_GUI /c /Fo:"%OUT%\obj\no_gui.obj" "%ROOT%\tools\rectest\test_plugin_gui_fixture.cpp"
if errorlevel 1 exit /b 1
link /NOLOGO /DLL /OUT:"%OUT%\plugins\no_gui.dll" /IMPLIB:"%OUT%\obj\no_gui.lib" "%OUT%\obj\no_gui.obj" kernel32.lib user32.lib
if errorlevel 1 exit /b 1
cl %CL_OPT% /DSWPLUGIN_BUILD_DLL /DSWPLUGIN_GUI_BUILD_DLL /DTEST_GUI_VARIANT=4 /DTEST_PLUGIN_ID=\"Webmap\" /c /Fo:"%OUT%\obj\bad_id_upper.obj" "%ROOT%\tools\rectest\test_plugin_gui_fixture.cpp"
if errorlevel 1 exit /b 1
link /NOLOGO /DLL /OUT:"%OUT%\plugins\bad_id_upper.dll" /IMPLIB:"%OUT%\obj\bad_id_upper.lib" "%OUT%\obj\bad_id_upper.obj" kernel32.lib user32.lib
if errorlevel 1 exit /b 1
cl %CL_OPT% /DSWPLUGIN_BUILD_DLL /DSWPLUGIN_GUI_BUILD_DLL /DTEST_GUI_VARIANT=5 /DTEST_PLUGIN_ID=\"..\\x\" /c /Fo:"%OUT%\obj\bad_id_path.obj" "%ROOT%\tools\rectest\test_plugin_gui_fixture.cpp"
if errorlevel 1 exit /b 1
link /NOLOGO /DLL /OUT:"%OUT%\plugins\bad_id_path.dll" /IMPLIB:"%OUT%\obj\bad_id_path.lib" "%OUT%\obj\bad_id_path.obj" kernel32.lib user32.lib
if errorlevel 1 exit /b 1

echo === Plugin GUI host ===
cl %CL_OPT% /Fo:"%OUT%\obj\test_plugin_gui_host.obj" /Fe:"%OUT%\test_plugin_gui_host.exe" "%ROOT%\tools\rectest\test_plugin_gui_host.cpp" /link kernel32.lib user32.lib advapi32.lib ole32.lib ws2_32.lib
if errorlevel 1 exit /b 1
"%OUT%\test_plugin_gui_host.exe" "%OUT%\plugins" "%OUT%\fixture-trace.txt"
if errorlevel 1 exit /b 1
exit /b 0
