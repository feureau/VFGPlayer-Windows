@echo off
setlocal
set "VFG_PROOF="
cd /d "%~dp0" || exit /b 1
echo This will install Python packages into a private environment, test mpv
echo and offer to register VFG Player for this Windows account.
echo Keep this folder in a permanent location such as C:\VFGPlayer.
pause
if not exist ".venv\Scripts\python.exe" py -3.12 -m venv .venv
if not exist ".venv\Scripts\python.exe" goto fail
set "PY=.venv\Scripts\python.exe"
"%PY%" -I -m pip install "torch==2.11.0+cu128" --index-url https://download.pytorch.org/whl/cu128 || goto fail
"%PY%" -I -m pip install "nvidia-vfx==0.2.1.0" numpy vapoursynth av || goto fail
"%PY%" -I -m pip check || goto fail
"%PY%" -I movie.vpy test || goto fail
"%PY%" -I check.py || goto fail
"%SystemRoot%\Microsoft.NET\Framework64\v4.0.30319\csc.exe" /nologo /target:winexe /platform:x64 /out:VFGPlayer.exe /reference:System.Windows.Forms.dll Launcher.cs || goto fail
"%PY%" -I player.py setup || goto fail
exit /b 0
:fail
echo Setup stopped. Check the error above and setup.log if present.
pause
exit /b 1
