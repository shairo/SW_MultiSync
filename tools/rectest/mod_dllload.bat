@echo off
rem Builds swhook.dll + mods\webmap.dll + two broken MODs + test_dllload into OUT (default build\dl), lays out one
rem folder per case with a fresh swhook.ini, and runs test_dllload on each (ports 28299..28304; never the live 28215).
rem Usage (from the repo root): tools\rectest\mod_dllload.bat [OUT]
setlocal
set OUT=%~1
if "%OUT%"=="" set OUT=build\dl
call "C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat" >nul 2>&1
if exist "%OUT%" rmdir /s /q "%OUT%"
mkdir "%OUT%\obj"
set CL_OPT=/nologo /std:c++17 /O2 /EHsc /W3 /utf-8 /D_CRT_SECURE_NO_WARNINGS
cl %CL_OPT% /LD /Fe:"%OUT%\swhook.dll" /Fo:"%OUT%\obj\\" src\hook\dllmain.cpp /link kernel32.lib user32.lib ws2_32.lib || exit /b 1
cl %CL_OPT% /LD /DSWMOD_BUILD_DLL /Fe:"%OUT%\obj\webmap.dll" /Fo:"%OUT%\obj\\" mods\webmap\webmap.cpp || exit /b 1
cl %CL_OPT% /LD /Fe:"%OUT%\obj\noexport.dll" /Fo:"%OUT%\obj\noexport.obj" tools\rectest\test_badmod.cpp || exit /b 1
cl %CL_OPT% /LD /DSWMOD_BUILD_DLL /DTEST_BAD_ABI /Fe:"%OUT%\obj\badabi.dll" /Fo:"%OUT%\obj\badabi.obj" tools\rectest\test_badmod.cpp || exit /b 1
cl %CL_OPT% /Fe:"%OUT%\test_dllload.exe" /Fo:"%OUT%\obj\\" tools\rectest\test_dllload.cpp /link ws2_32.lib || exit /b 1
set FAIL=0
call :case webmap 28299 1 0 0 webmap
call :case legacy 28300 1 1 0 webmap
call :case bom 28304 1 1 1 webmap
call :case nomods 28301 1 0 0 none
call :case disabled 28302 0 0 0 webmap
call :case badmods 28303 1 0 0 bad
echo === mod_dllload: %FAIL% case(s) failed ===
exit /b %FAIL%

:case
set D=%OUT%\case_%1
mkdir "%D%"
copy /y "%OUT%\swhook.dll" "%D%\" >nul
if not "%6"=="none" mkdir "%D%\mods" & copy /y "%OUT%\obj\webmap.dll" "%D%\mods\" >nul
if "%6"=="bad" copy /y "%OUT%\obj\noexport.dll" "%D%\mods\00_noexport.dll" >nul & copy /y "%OUT%\obj\badabi.dll" "%D%\mods\01_badabi.dll" >nul
if "%5"=="1" (powershell -NoProfile -Command "[IO.File]::WriteAllText('%D%\swhook.ini', [char]0xFEFF + 'ipcPort=%2' + [char]13 + [char]10, (New-Object Text.UTF8Encoding $false))") else (> "%D%\swhook.ini" echo ipcPort=%2)
>> "%D%\swhook.ini" echo modsEnabled=%3
if "%4"=="1" >> "%D%\swhook.ini" echo addonTank=1
>> "%D%\swhook.ini" echo capture=0
rem bom: the [mod.webmap] value (0) must win over the old root key (1)
if "%5"=="1" (>> "%D%\swhook.ini" echo [mod.webmap]) & if "%5"=="1" (>> "%D%\swhook.ini" echo addonTank=0)
echo --- case %1
"%OUT%\test_dllload.exe" "%CD%\%D%\swhook.dll" %2 %1 "%CD%\%D%\swhook.ini"
if errorlevel 1 set /a FAIL+=1
exit /b 0
