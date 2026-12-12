@echo off
rem Compile and run the offline track check. Paths are relative to the caller.
setlocal EnableExtensions
set "OUT=%~dp0..\build\frame_export"
call "%~dp0msvc_env.bat"
if errorlevel 1 exit /b 1
if not exist "%OUT%" mkdir "%OUT%"
cl /nologo /std:c++17 /O2 /W4 /WX /MD /EHsc /utf-8 "%~dp0check_frame_export.cpp" /Fo:"%OUT%\check.obj" /Fe:"%OUT%\check.exe"
if errorlevel 1 exit /b 1
if /i "%~1"=="--build-only" exit /b 0
"%OUT%\check.exe" %*
exit /b %errorlevel%
