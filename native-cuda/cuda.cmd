@echo off
setlocal
cd /d "%~dp0"
if not exist build\mpv mkdir build\mpv
set "TEMP=%cd%\build"
set "TMP=%TEMP%"
for /f "tokens=*" %%i in ('"%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath') do set "VSROOT=%%i"
call "%VSROOT%\VC\Auxiliary\Build\vcvars64.bat" || exit /b 1
pushd build
nvcc -std=c++17 -O3 -arch=sm_89 -Xcompiler /EHsc -shared ..\vfg.cu -lcuda -o mpv\vfg_cuda.dll
exit /b %errorlevel%
