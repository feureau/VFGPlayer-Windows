@echo off
setlocal
set "VFG_PROOF="
cd /d "%~dp0" || exit /b 1
echo This will verify Python packages (using system Python, no .venv),
echo compile VFGPlayer.exe, test mpv, and offer per-user registration.
echo Keep this folder in a permanent location such as C:\VFGPlayer.
pause
where python >nul 2>nul || goto fail
python -c "import sys, struct; assert sys.version_info >= (3, 12) and struct.calcsize('P') == 8, sys.version" || goto fail
python -c "import nvvfx" >nul 2>nul || python -m pip install "nvidia-vfx==0.2.1.0" --extra-index-url https://pypi.nvidia.com/ || goto fail
python -c "import vapoursynth" >nul 2>nul || python -m pip install vapoursynth || goto fail
python -c "import torch" >nul 2>nul || python -m pip install "torch" --index-url https://download.pytorch.org/whl/cu128 || goto fail
python -c "import numpy" >nul 2>nul || python -m pip install numpy || goto fail
python -c "import av" >nul 2>nul || python -m pip install av || goto fail
python -I -c "import nvvfx, vapoursynth, torch, numpy, av" || goto fail
python -I movie.vpy test || goto fail
python -I check.py || goto fail
python -I test_player.py || goto fail
"%SystemRoot%\Microsoft.NET\Framework64\v4.0.30319\csc.exe" /nologo /target:winexe /platform:x64 /out:VFGPlayer.exe /reference:System.Windows.Forms.dll Launcher.cs || goto fail
python -I player.py setup || goto fail
exit /b 0
:fail
echo Setup stopped. Check the error above and setup.log if present.
pause
exit /b 1
