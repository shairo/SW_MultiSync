@echo off
rem ROOT, OUT and CL_OPT come from the caller. Arguments are name, source and DLL directory.
cl %CL_OPT% /DSWPLUGIN_BUILD_DLL %FIXTURE_DEFINES% /c /Fo:"%OUT%\obj\%~1.obj" "%ROOT%\tools\rectest\%~2.cpp" || exit /b 1
link /NOLOGO /DLL /OUT:"%~3\%~1.dll" /IMPLIB:"%OUT%\obj\%~1.lib" "%OUT%\obj\%~1.obj" kernel32.lib user32.lib || exit /b 1
exit /b 0
