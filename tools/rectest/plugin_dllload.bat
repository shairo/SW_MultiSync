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
call :fixture provider 1 || exit /b 1
call :fixture dependent 2 || exit /b 1
call :fixture independent 3 || exit /b 1
call :fixture initfail 4 || exit /b 1
call :fixture badabi 5 || exit /b 1
call :fixture low_provider 6 || exit /b 1
call :fixture lowdep 7 || exit /b 1
call :fixture missingdep 8 || exit /b 1
call :fixture selfcycle 9 || exit /b 1
call :fixture cycle_a 10 || exit /b 1
call :fixture cycle_b 11 || exit /b 1
call :fixture cycle_tail 12 || exit /b 1
call :fixture optional_a 13 || exit /b 1
call :fixture optional_b 14 || exit /b 1
call :fixture optional_missing 15 || exit /b 1
call :fixture duplicate_a 16 || exit /b 1
call :fixture duplicate_b 17 || exit /b 1
call :fixture dependent_initfail 18 || exit /b 1
call :fixture configtest 21 || exit /b 1
call :fixture sibling 22 || exit /b 1
call :fixture optional_low 25 || exit /b 1
call :fixture no_describe 3 /DTEST_MISSING_DESCRIBE || exit /b 1
call :fixture no_init 3 /DTEST_MISSING_INIT || exit /b 1
call :fixture cfgmismatch 26 || exit /b 1
call :fixture notable 3 /DTEST_MISSING_TABLE || exit /b 1
call :fixture cfgprobe 27 || exit /b 1
call :fixture tblcons 28 || exit /b 1
call :fixture tblcons_initfail 28 /DTEST_TBL_INITFAIL || exit /b 1
call :fixture tblprov 29 || exit /b 1
call :fixture tblprov_legacy 30 || exit /b 1
call :fixture tblprov_mismatch 31 || exit /b 1

echo === real DLL test harness ===
cl %CL_OPT% /c /Fo:"%OUT%\obj\test_plugin_dllload.obj" "%ROOT%\tools\rectest\test_plugin_dllload.cpp" || exit /b 1
link /NOLOGO /OUT:"%OUT%\test_plugin_dllload.exe" "%OUT%\obj\test_plugin_dllload.obj" ws2_32.lib || exit /b 1

echo === settings screen against the real DLL ===
cl %CL_OPT% /Fo:"%OUT%\obj\test_plugin_gui_real.obj" /Fe:"%OUT%\test_plugin_gui_real.exe" "%ROOT%\tools\rectest\test_plugin_gui_real.cpp" /link user32.lib gdi32.lib comctl32.lib ole32.lib advapi32.lib ws2_32.lib kernel32.lib || exit /b 1

call :case_order || set /a FAIL+=1
call :case_missing || set /a FAIL+=1
call :case_version || set /a FAIL+=1
call :case_initfail || set /a FAIL+=1
call :case_abi || set /a FAIL+=1
call :case_exports || set /a FAIL+=1
call :case_duplicate || set /a FAIL+=1
call :case_selfcycle || set /a FAIL+=1
call :case_cycles || set /a FAIL+=1
call :case_optional || set /a FAIL+=1
call :case_disabled || set /a FAIL+=1
call :case_empty || set /a FAIL+=1
call :case_reload || set /a FAIL+=1
call :case_probe_legacy || set /a FAIL+=1
call :case_probe_drone_zero || set /a FAIL+=1
call :case_config || set /a FAIL+=1
call :case_tbl_missing || set /a FAIL+=1
call :case_tbl_legacy || set /a FAIL+=1
call :case_tbl_mismatch || set /a FAIL+=1
call :case_tbl_initfail || set /a FAIL+=1
call :case_tbl_both || set /a FAIL+=1
call :case_tbl_unload || set /a FAIL+=1
call :case_config_table || set /a FAIL+=1
call :case_gui_real || set /a FAIL+=1
set RESULT_COUNT=0
for /f "usebackq delims=" %%L in (`findstr /s /c:"RESULT:" "%OUT%\results\*.txt"`) do set /a RESULT_COUNT+=1
set OK_COUNT=0
for /f "usebackq delims=" %%L in (`findstr /s /c:"RESULT: ok" "%OUT%\results\*.txt"`) do set /a OK_COUNT+=1
if not "%RESULT_COUNT%"=="24" (echo RESULT line count mismatch: %RESULT_COUNT% of 24 & set /a FAIL+=1)
if not "%OK_COUNT%"=="%RESULT_COUNT%" (echo RESULT ok count mismatch: %OK_COUNT% of %RESULT_COUNT% & set /a FAIL+=1)
echo RESULT lines: %RESULT_COUNT% / 24; ok: %OK_COUNT%
echo === plugin_dllload: %FAIL% case(s) failed ===
exit /b %FAIL%

:fixture
set NAME=%1
set KIND=%2
set EXTRA=%3
cl %CL_OPT% /DSWPLUGIN_BUILD_DLL /DTEST_PLUGIN_KIND=%KIND% %EXTRA% /c /Fo:"%OUT%\obj\%NAME%.obj" "%ROOT%\tools\rectest\test_badplugin.cpp" || exit /b 1
link /NOLOGO /DLL /OUT:"%OUT%\obj\%NAME%.dll" /IMPLIB:"%OUT%\obj\%NAME%.lib" "%OUT%\obj\%NAME%.obj" kernel32.lib || exit /b 1
exit /b 0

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
"%OUT%\test_plugin_dllload.exe" "%D%\swhook.dll" %PORT% %CASE% "%D%\swhook.ini" > "%OUT%\results\%CASE%.txt" 2>&1
set RC=%ERRORLEVEL%
type "%OUT%\results\%CASE%.txt"
findstr /c:"RESULT: ok" "%OUT%\results\%CASE%.txt" >nul || set RC=1
popd
exit /b %RC%

:case_order
call :begin order 28401 1
copy /y "%OUT%\obj\dependent.dll" "%D%\plugins\00_dependent.dll" >nul
copy /y "%OUT%\obj\independent.dll" "%D%\plugins\50_independent.dll" >nul
copy /y "%OUT%\obj\provider.dll" "%D%\plugins\99_provider.dll" >nul
call :run order 28401
exit /b %ERRORLEVEL%

:case_missing
call :begin missing 28402 1
copy /y "%OUT%\obj\missingdep.dll" "%D%\plugins\missingdep.dll" >nul
copy /y "%OUT%\obj\independent.dll" "%D%\plugins\independent.dll" >nul
call :run missing 28402
exit /b %ERRORLEVEL%

:case_version
call :begin version 28403 1
copy /y "%OUT%\obj\low_provider.dll" "%D%\plugins\provider.dll" >nul
copy /y "%OUT%\obj\lowdep.dll" "%D%\plugins\lowdep.dll" >nul
call :run version 28403
exit /b %ERRORLEVEL%

:case_initfail
call :begin initfail 28404 1
copy /y "%OUT%\obj\initfail.dll" "%D%\plugins\initfail.dll" >nul
copy /y "%OUT%\obj\dependent_initfail.dll" "%D%\plugins\dependent_initfail.dll" >nul
copy /y "%OUT%\obj\independent.dll" "%D%\plugins\independent.dll" >nul
call :run initfail 28404
exit /b %ERRORLEVEL%

:case_abi
call :begin abi 28405 1
copy /y "%OUT%\obj\badabi.dll" "%D%\plugins\badabi.dll" >nul
call :run abi 28405
exit /b %ERRORLEVEL%

:case_exports
call :begin exports 28406 1
copy /y "%OUT%\obj\no_describe.dll" "%D%\plugins\00_no_describe.dll" >nul
copy /y "%OUT%\obj\no_init.dll" "%D%\plugins\01_no_init.dll" >nul
call :run exports 28406
exit /b %ERRORLEVEL%

:case_duplicate
call :begin duplicate 28407 1
copy /y "%OUT%\obj\duplicate_a.dll" "%D%\plugins\00_duplicate_a.dll" >nul
copy /y "%OUT%\obj\duplicate_b.dll" "%D%\plugins\99_duplicate_b.dll" >nul
copy /y "%OUT%\obj\independent.dll" "%D%\plugins\independent.dll" >nul
call :run duplicate 28407
exit /b %ERRORLEVEL%

:case_selfcycle
call :begin selfcycle 28408 1
copy /y "%OUT%\obj\selfcycle.dll" "%D%\plugins\selfcycle.dll" >nul
call :run selfcycle 28408
exit /b %ERRORLEVEL%

:case_cycles
call :begin cycles 28409 1
copy /y "%OUT%\obj\cycle_a.dll" "%D%\plugins\cycle_a.dll" >nul
copy /y "%OUT%\obj\cycle_b.dll" "%D%\plugins\cycle_b.dll" >nul
copy /y "%OUT%\obj\cycle_tail.dll" "%D%\plugins\cycle_tail.dll" >nul
copy /y "%OUT%\obj\independent.dll" "%D%\plugins\independent.dll" >nul
call :run cycles 28409
exit /b %ERRORLEVEL%

:case_optional
call :begin optional 28410 1
copy /y "%OUT%\obj\optional_a.dll" "%D%\plugins\optional_a.dll" >nul
copy /y "%OUT%\obj\optional_b.dll" "%D%\plugins\optional_b.dll" >nul
copy /y "%OUT%\obj\optional_missing.dll" "%D%\plugins\optional_missing.dll" >nul
rem the too-old optional provider sorts first, so it is already active when optional_low initializes
copy /y "%OUT%\obj\provider.dll" "%D%\plugins\00_provider.dll" >nul
copy /y "%OUT%\obj\optional_low.dll" "%D%\plugins\01_optional_low.dll" >nul
call :run optional 28410
exit /b %ERRORLEVEL%

:case_disabled
call :begin disabled 28411 0
copy /y "%OUT%\obj\provider.dll" "%D%\plugins\provider.dll" >nul
call :run disabled 28411
exit /b %ERRORLEVEL%

:case_empty
call :begin empty 28412 1
call :run empty 28412
exit /b %ERRORLEVEL%

:case_reload
call :begin reload 28413 1
copy /y "%OUT%\obj\dependent.dll" "%D%\plugins\00_dependent.dll" >nul
copy /y "%OUT%\obj\provider.dll" "%D%\plugins\99_provider.dll" >nul
call :run reload 28413
exit /b %ERRORLEVEL%

:case_probe_legacy
rem legacy keys: a root value and a section value from before the rename are ignored by the host
call :begin probe_legacy 28414 1
copy /y "%OUT%\obj\cfgprobe.dll" "%D%\plugins\cfgprobe.dll" >nul
>>"%D%\swhook.ini" echo gamma=1
>>"%D%\swhook.ini" echo poses=1
>>"%D%\swhook.ini" echo [mod.cfgprobe]
>>"%D%\swhook.ini" echo gamma=1
call :run probe_legacy 28414
exit /b %ERRORLEVEL%

:case_probe_drone_zero
rem the probe's INI with an explicit alpha = 0 is written by the harness before the host loads
call :begin probe_drone_zero 28422 1
copy /y "%OUT%\obj\cfgprobe.dll" "%D%\plugins\cfgprobe.dll" >nul
call :run probe_drone_zero 28422
exit /b %ERRORLEVEL%

:case_config
call :begin config 28415 1
copy /y "%OUT%\obj\configtest.dll" "%D%\plugins\configtest.dll" >nul
copy /y "%OUT%\obj\sibling.dll" "%D%\plugins\sibling.dll" >nul
call :run config 28415
exit /b %ERRORLEVEL%

:case_tbl_missing
call :begin tbl_missing 28416 1
copy /y "%OUT%\obj\tblcons.dll" "%D%\plugins\tblcons.dll" >nul
copy /y "%OUT%\obj\independent.dll" "%D%\plugins\independent.dll" >nul
call :run tbl_missing 28416
exit /b %ERRORLEVEL%

:case_tbl_legacy
call :begin tbl_legacy 28417 1
copy /y "%OUT%\obj\tblprov_legacy.dll" "%D%\plugins\tblprov.dll" >nul
copy /y "%OUT%\obj\tblcons.dll" "%D%\plugins\tblcons.dll" >nul
copy /y "%OUT%\obj\independent.dll" "%D%\plugins\independent.dll" >nul
call :run tbl_legacy 28417
exit /b %ERRORLEVEL%

:case_tbl_mismatch
call :begin tbl_mismatch 28418 1
copy /y "%OUT%\obj\tblprov_mismatch.dll" "%D%\plugins\tblprov.dll" >nul
copy /y "%OUT%\obj\tblcons.dll" "%D%\plugins\tblcons.dll" >nul
copy /y "%OUT%\obj\independent.dll" "%D%\plugins\independent.dll" >nul
call :run tbl_mismatch 28418
exit /b %ERRORLEVEL%

:case_tbl_initfail
call :begin tbl_initfail 28419 1
copy /y "%OUT%\obj\tblprov.dll" "%D%\plugins\tblprov.dll" >nul
copy /y "%OUT%\obj\tblcons_initfail.dll" "%D%\plugins\tblcons.dll" >nul
copy /y "%OUT%\obj\independent.dll" "%D%\plugins\independent.dll" >nul
call :run tbl_initfail 28419
exit /b %ERRORLEVEL%

:case_tbl_both
rem the consumer's file sorts first, so the provider has to be initialized before it by dependency order
call :begin tbl_both 28420 1
copy /y "%OUT%\obj\tblcons.dll" "%D%\plugins\00_tblcons.dll" >nul
copy /y "%OUT%\obj\tblprov.dll" "%D%\plugins\99_tblprov.dll" >nul
call :run tbl_both 28420
exit /b %ERRORLEVEL%

:case_tbl_unload
call :begin tbl_unload 28421 1
copy /y "%OUT%\obj\tblcons.dll" "%D%\plugins\00_tblcons.dll" >nul
copy /y "%OUT%\obj\tblprov.dll" "%D%\plugins\99_tblprov.dll" >nul
call :run tbl_unload 28421
exit /b %ERRORLEVEL%

:case_config_table
call :begin config_table 28423 1
copy /y "%OUT%\obj\cfgmismatch.dll" "%D%\plugins\00_cfgmismatch.dll" >nul
copy /y "%OUT%\obj\notable.dll" "%D%\plugins\01_notable.dll" >nul
copy /y "%OUT%\obj\provider.dll" "%D%\plugins\02_provider.dll" >nul
call :run config_table 28423
exit /b %ERRORLEVEL%

:case_gui_real
call :begin gui_real 28424 1
mkdir "%D%\gui\plugins"
copy /y "%OUT%\obj\cfgscreen.dll" "%D%\plugins\cfgscreen.dll" >nul
copy /y "%OUT%\obj\cfgscreen.dll" "%D%\gui\plugins\cfgscreen.dll" >nul
echo --- gui_real
pushd "%D%"
"%OUT%\test_plugin_gui_real.exe" "%D%\swhook.dll" 28424 "%D%\gui" > "%OUT%\results\gui_real.txt" 2>&1
set RC=%ERRORLEVEL%
type "%OUT%\results\gui_real.txt"
findstr /c:"RESULT: ok" "%OUT%\results\gui_real.txt" >nul || set RC=1
popd
exit /b %RC%
