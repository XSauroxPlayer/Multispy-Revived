@echo off
rem Builds msvfw32.dll and Multispy.exe (Visual Studio 2022 with C++ and its CMake) and copies them into game\.
setlocal
set CMAKE=cmake
where cmake >nul 2>nul || set CMAKE="C:\Program Files\Microsoft Visual Studio\2022\Community\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
%CMAKE% -S "%~dp0wrapper" -B "%~dp0wrapper\build" -A Win32 || exit /b 1
%CMAKE% --build "%~dp0wrapper\build" --config Release -- /m /v:minimal || exit /b 1
if exist "%~dp0game\DATA\spy32.exe" (
    copy /y "%~dp0wrapper\build\msvfw32\Release\msvfw32.dll" "%~dp0game\DATA\" >nul
    copy /y "%~dp0wrapper\build\launcher\Release\Multispy.exe" "%~dp0game\" >nul
    copy /y "%~dp0wrapper\SPY32.INI" "%~dp0game\DATA\" >nul
    if not exist "%~dp0game\multispy.ini" copy "%~dp0wrapper\multispy.ini" "%~dp0game\" >nul
    echo Copied msvfw32.dll, Multispy.exe and the settings into game\
)
