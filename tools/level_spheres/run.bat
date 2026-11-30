@echo off
rem The offline test of src/level_spheres.h (a made-up level of boxes): build and run.
call "C:\Program Files\Microsoft Visual Studio\18\Community\VC\Auxiliary\Build\vcvars64.bat" > nul
cd /d %~dp0
cl /nologo /O2 /EHsc /std:c++17 /I..\..\src level_test.cpp > build.log
if errorlevel 1 (type build.log & exit /b 1)
"%~dp0level_test.exe"
