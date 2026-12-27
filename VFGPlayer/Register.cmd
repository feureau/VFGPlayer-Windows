@echo off
setlocal
set "VFG_PROOF="
cd /d "%~dp0" || exit /b 1
python -I player.py setup
if errorlevel 1 (
    echo.
    echo Registration failed. Check setup.log if present.
    pause
    exit /b 1
)
exit /b 0
