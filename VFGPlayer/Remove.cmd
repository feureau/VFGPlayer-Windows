@echo off
cd /d "%~dp0" || exit /b 1
".venv\Scripts\python.exe" -I player.py remove
pause
