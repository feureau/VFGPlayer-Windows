@echo off
cd /d "%~dp0" || exit /b 1
python -I player.py remove
pause
