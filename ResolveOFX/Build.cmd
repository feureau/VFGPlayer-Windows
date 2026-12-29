@echo off
setlocal
cd /d "%~dp0" || exit /b 1
python build_record.py %*
exit /b %ERRORLEVEL%
