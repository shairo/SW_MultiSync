@echo off
setlocal EnableExtensions
rem Build isolated plug-in DLL loading and per-plug-in configuration tests.
rem Run from the repository root: tools\rectest\plugin_dllload.bat [new-output-directory]
rem Only the test plug-ins under tools\rectest are built here; no product plug-in is used.
set ROOT=%CD%
set OUT=%~1
if "%OUT%"=="" set OUT=build\plugin_dllload
for %%I in ("%OUT%") do set OUT=%%~fI
if exist "%OUT%" (echo Output directory already exists: "%OUT%" & exit /b 2)
mkdir "%OUT%"
mkdir "%OUT%\obj"
mkdir "%OUT%\cases"
mkdir "%OUT%\results"
mkdir "%OUT%\tmp"
if errorlevel 1 exit /b 2
set TMP=%OUT%\tmp
set TEMP=%OUT%\tmp
set VS=C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools
if not exist "%VS%\VC\Auxiliary\Build\vcvars64.bat" set VS=C:\Program Files\Microsoft Visual Studio\2022\Community
call "%VS%\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if errorlevel 1 (echo vcvars64 failed & exit /b 1)
set CL_OPT=/nologo /std:c++17 /O2 /EHsc /W3 /utf-8 /D_CRT_SECURE_NO_WARNINGS
set FAIL=0

echo === shared plug-in configuration transactions ===
cl %CL_OPT% /Fo:"%OUT%\obj\test_pluginconfig.obj" /Fe:"%OUT%\test_pluginconfig.exe" "%ROOT%\tools\rectest\test_pluginconfig.cpp" || exit /b 1
"%OUT%\test_pluginconfig.exe" > "%OUT%\tmp\pluginconfig.txt" 2>&1 || set /a FAIL+=1
type "%OUT%\tmp\pluginconfig.txt"
findstr /c:"RESULT: ok" "%OUT%\tmp\pluginconfig.txt" >nul || set /a FAIL+=1

echo === isolated hook DLL ===
cl %CL_OPT% /c /Fo:"%OUT%\obj\dllmain.obj" "%ROOT%\src\hook\dllmain.cpp" || exit /b 1
link /NOLOGO /DLL /OUT:"%OUT%\swhook.dll" /IMPLIB:"%OUT%\obj\swhook.lib" "%OUT%\obj\dllmain.obj" kernel32.lib user32.lib ws2_32.lib ole32.lib || exit /b 1

echo === screen plug-in with a server side (test DLL) ===
cl %CL_OPT% /DSWPLUGIN_BUILD_DLL /DSWPLUGIN_GUI_BUILD_DLL /DTEST_GUI_SERVER=1 /DTEST_GUI_VARIANT=0 /DTEST_PLUGIN_ID=\"cfgscreen\" /c /Fo:"%OUT%\obj\cfgscreen.obj" "%ROOT%\tools\rectest\test_plugin_gui_fixture.cpp" || exit /b 1
link /NOLOGO /DLL /OUT:"%OUT%\obj\cfgscreen.dll" /IMPLIB:"%OUT%\obj\cfgscreen.lib" "%OUT%\obj\cfgscreen.obj" kernel32.lib user32.lib || exit /b 1

echo === plug-in versions: server and screen must agree ===
cl %CL_OPT% /Fo:"%OUT%\obj\test_plugin_versions.obj" /Fe:"%OUT%\test_plugin_versions.exe" "%ROOT%\tools\rectest\test_plugin_versions.cpp" || exit /b 1
"%OUT%\test_plugin_versions.exe" "%OUT%\obj\cfgscreen.dll" > "%OUT%\tmp\versions.txt" 2>&1 || set /a FAIL+=1
type "%OUT%\tmp\versions.txt"
findstr /c:"RESULT: ok (1 with a screen)" "%OUT%\tmp\versions.txt" >nul || set /a FAIL+=1
cl %CL_OPT% /DSWPLUGIN_BUILD_DLL /DSWPLUGIN_GUI_BUILD_DLL /DTEST_GUI_VARIANT=2 /c /Fo:"%OUT%\obj\mismatch_version.obj" "%ROOT%\tools\rectest\test_plugin_gui_fixture.cpp" || exit /b 1
link /NOLOGO /DLL /OUT:"%OUT%\obj\mismatch_version.dll" /IMPLIB:"%OUT%\obj\mismatch_version.lib" "%OUT%\obj\mismatch_version.obj" kernel32.lib user32.lib || exit /b 1
"%OUT%\test_plugin_versions.exe" "%OUT%\obj\mismatch_version.dll" > "%OUT%\tmp\mismatch.txt" 2>&1 && set /a FAIL+=1
type "%OUT%\tmp\mismatch.txt"

echo === test plug-in DLLs ===
rem Each row names the output DLL, kind and optional define.
for %%F in (
  "provider,1,NONE"
  "dependent,2,NONE"
  "independent,3,NONE"
  "initfail,4,NONE"
  "badabi,5,NONE"
  "low_provider,6,NONE"
  "lowdep,7,NONE"
  "missingdep,8,NONE"
  "selfcycle,9,NONE"
  "cycle_a,10,NONE"
  "cycle_b,11,NONE"
  "cycle_tail,12,NONE"
  "optional_a,13,NONE"
  "optional_b,14,NONE"
  "optional_missing,15,NONE"
  "duplicate_a,16,NONE"
  "duplicate_b,17,NONE"
  "dependent_initfail,18,NONE"
  "configtest,21,NONE"
  "sibling,22,NONE"
  "optional_low,25,NONE"
  "no_describe,3,/DTEST_MISSING_DESCRIBE"
  "no_init,3,/DTEST_MISSING_INIT"
  "cfgmismatch,26,NONE"
  "notable,3,/DTEST_MISSING_TABLE"
  "cfgprobe,27,NONE"
  "tblcons,28,NONE"
  "tblcons_initfail,28,/DTEST_TBL_INITFAIL"
  "tblprov,29,NONE"
  "tblprov_legacy,30,NONE"
  "tblprov_mismatch,31,NONE"
) do (call :fixture_row %%F || exit /b 1)

echo === real DLL test harness ===
cl %CL_OPT% /Fo:"%OUT%\obj\test_ipc_command.obj" /Fe:"%OUT%\test_ipc_command.exe" "%ROOT%\tools\rectest\test_ipc_command.cpp" || exit /b 1
"%OUT%\test_ipc_command.exe" || exit /b 1
cl %CL_OPT% /Fo:"%OUT%\obj\test_pluginhost.obj" /Fe:"%OUT%\test_pluginhost.exe" "%ROOT%\tools\rectest\test_pluginhost.cpp" || exit /b 1
"%OUT%\test_pluginhost.exe" || exit /b 1
cl %CL_OPT% /c /Fo:"%OUT%\obj\test_plugin_dllload.obj" "%ROOT%\tools\rectest\test_plugin_dllload.cpp" || exit /b 1
link /NOLOGO /OUT:"%OUT%\test_plugin_dllload.exe" "%OUT%\obj\test_plugin_dllload.obj" ws2_32.lib || exit /b 1

echo === settings screen against the real DLL ===
cl %CL_OPT% /Fo:"%OUT%\obj\test_plugin_gui_real.obj" /Fe:"%OUT%\test_plugin_gui_real.exe" "%ROOT%\tools\rectest\test_plugin_gui_real.cpp" /link user32.lib gdi32.lib comctl32.lib ole32.lib advapi32.lib ws2_32.lib kernel32.lib || exit /b 1

call :case_row order 28401 1 "dependent:00_dependent independent:50_independent provider:99_provider" || set /a FAIL+=1
call :case_row missing 28402 1 "missingdep:missingdep independent:independent" || set /a FAIL+=1
call :case_row version 28403 1 "low_provider:provider lowdep:lowdep" || set /a FAIL+=1
call :case_row initfail 28404 1 "initfail:initfail dependent_initfail:dependent_initfail independent:independent" || set /a FAIL+=1
call :case_row abi 28405 1 "badabi:badabi" || set /a FAIL+=1
call :case_row exports 28406 1 "no_describe:00_no_describe no_init:01_no_init" || set /a FAIL+=1
call :case_row duplicate 28407 1 "duplicate_a:00_duplicate_a duplicate_b:99_duplicate_b independent:independent" || set /a FAIL+=1
call :case_row selfcycle 28408 1 "selfcycle:selfcycle" || set /a FAIL+=1
call :case_row cycles 28409 1 "cycle_a:cycle_a cycle_b:cycle_b cycle_tail:cycle_tail independent:independent" || set /a FAIL+=1
call :case_row optional 28410 1 "optional_a:optional_a optional_b:optional_b optional_missing:optional_missing provider:00_provider optional_low:01_optional_low" || set /a FAIL+=1
call :case_row disabled 28411 0 "provider:provider" || set /a FAIL+=1
call :case_row empty 28412 1 "" || set /a FAIL+=1
call :case_row reload 28413 1 "dependent:00_dependent provider:99_provider" || set /a FAIL+=1
call :case_row probe_legacy 28414 1 "cfgprobe:cfgprobe" || set /a FAIL+=1
call :case_row probe_drone_zero 28422 1 "cfgprobe:cfgprobe" || set /a FAIL+=1
call :case_row config 28415 1 "configtest:configtest sibling:sibling" || set /a FAIL+=1
call :case_row tbl_missing 28416 1 "tblcons:tblcons independent:independent" || set /a FAIL+=1
call :case_row tbl_legacy 28417 1 "tblprov_legacy:tblprov tblcons:tblcons independent:independent" || set /a FAIL+=1
call :case_row tbl_mismatch 28418 1 "tblprov_mismatch:tblprov tblcons:tblcons independent:independent" || set /a FAIL+=1
call :case_row tbl_initfail 28419 1 "tblprov:tblprov tblcons_initfail:tblcons independent:independent" || set /a FAIL+=1
call :case_row tbl_both 28420 1 "tblcons:00_tblcons tblprov:99_tblprov" || set /a FAIL+=1
call :case_row tbl_unload 28421 1 "tblcons:00_tblcons tblprov:99_tblprov" || set /a FAIL+=1
call :case_row config_table 28423 1 "cfgmismatch:00_cfgmismatch notable:01_notable provider:02_provider" || set /a FAIL+=1
call :case_row gui_real 28424 1 "cfgscreen:cfgscreen" || set /a FAIL+=1
set RESULT_COUNT=0
for /f "usebackq delims=" %%L in (`findstr /s /c:"RESULT:" "%OUT%\results\*.txt"`) do set /a RESULT_COUNT+=1
set OK_COUNT=0
for /f "usebackq delims=" %%L in (`findstr /s /c:"RESULT: ok" "%OUT%\results\*.txt"`) do set /a OK_COUNT+=1
if not "%RESULT_COUNT%"=="24" (echo RESULT line count mismatch: %RESULT_COUNT% of 24 & set /a FAIL+=1)
if not "%OK_COUNT%"=="%RESULT_COUNT%" (echo RESULT ok count mismatch: %OK_COUNT% of %RESULT_COUNT% & set /a FAIL+=1)
echo RESULT lines: %RESULT_COUNT% / 24; ok: %OK_COUNT%
echo === plugin_dllload: %FAIL% case(s) failed ===
exit /b %FAIL%

:fixture_row
for /f "tokens=1,2,3 delims=," %%A in ("%~1") do call :fixture %%A %%B %%C
exit /b %ERRORLEVEL%

:fixture
set FIXTURE_DEFINES=/DTEST_PLUGIN_KIND=%2 %3
if "%3"=="NONE" set FIXTURE_DEFINES=/DTEST_PLUGIN_KIND=%2
call "%ROOT%\tools\rectest\build_fixture.bat" %1 test_badplugin "%OUT%\obj"
exit /b %ERRORLEVEL%

:begin
set CASE=%1
set PORT=%2
set ENABLED=%3
set D=%OUT%\cases\%CASE%
mkdir "%D%\plugins"
copy /y "%OUT%\swhook.dll" "%D%\swhook.dll" >nul
>"%D%\swhook.ini" echo ipcPort=%PORT%
>>"%D%\swhook.ini" echo pluginsEnabled=%ENABLED%
>>"%D%\swhook.ini" echo capture=0
>>"%D%\swhook.ini" echo log=0
exit /b 0

:run
set CASE=%1
set PORT=%2
set D=%OUT%\cases\%CASE%
echo --- %CASE%
pushd "%D%"
if "%CASE%"=="gui_real" (
  "%OUT%\test_plugin_gui_real.exe" "%D%\swhook.dll" %PORT% "%D%\gui" > "%OUT%\results\%CASE%.txt" 2>&1
) else (
  "%OUT%\test_plugin_dllload.exe" "%D%\swhook.dll" %PORT% %CASE% "%D%\swhook.ini" > "%OUT%\results\%CASE%.txt" 2>&1
)
set RC=%ERRORLEVEL%
type "%OUT%\results\%CASE%.txt"
findstr /c:"RESULT: ok" "%OUT%\results\%CASE%.txt" >nul || set RC=1
popd
exit /b %RC%

:case_row
call :begin %1 %2 %3
for %%P in (%~4) do call :copy_fixture %%P || exit /b 1
if "%1"=="probe_legacy" (
  >>"%D%\swhook.ini" echo gamma=1
  >>"%D%\swhook.ini" echo poses=1
  >>"%D%\swhook.ini" echo [mod.cfgprobe]
  >>"%D%\swhook.ini" echo gamma=1
)
if "%1"=="gui_real" (
  mkdir "%D%\gui\plugins"
  copy /y "%OUT%\obj\cfgscreen.dll" "%D%\gui\plugins\cfgscreen.dll" >nul || exit /b 1
)
call :run %1 %2
exit /b %ERRORLEVEL%

:copy_fixture
for /f "tokens=1,2 delims=:" %%A in ("%~1") do copy /y "%OUT%\obj\%%A.dll" "%D%\plugins\%%B.dll" >nul
exit /b %ERRORLEVEL%
