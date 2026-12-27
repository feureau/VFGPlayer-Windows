@echo off
setlocal
cd /d "%~dp0" || exit /b 1

set "SRC=%~dp0build\MaxineVFG.ofx.bundle"
set "DST=C:\Program Files\Common Files\OFX\Plugins\MaxineVFG.ofx.bundle"

if not exist "%SRC%\Contents\Win64\MaxineVFG.ofx" (
    echo Build output not found. Run Build.cmd first.
    pause
    exit /b 1
)

net session >nul 2>nul
if errorlevel 1 (
    echo Requesting administrator privileges to install to "%DST%"...
    powershell -NoProfile -Command "Start-Process -FilePath '%~f0' -Verb RunAs -Wait"
    exit /b %ERRORLEVEL%
)

if exist "%DST%" rmdir /s /q "%DST%"
xcopy "%SRC%" "%DST%\" /E /I /Y >nul || (
    echo Failed to copy plugin bundle to "%DST%".
    pause
    exit /b 1
)

echo Installed MaxineVFG.ofx.bundle to "%DST%".
echo Restart DaVinci Resolve to load "NVIDIA Maxine -> Maxine VFG".
pause
exit /b 0
