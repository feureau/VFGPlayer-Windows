@echo off
setlocal
set "VFG_PROOF="
set "ERR="
cd /d "%~dp0" || exit /b 1

echo This will verify system Python 3.12+ (64-bit) and CUDA, install missing
echo packages (without .venv), run automated tests, compile VFGPlayer.exe,
echo test mpv + Maxine, and register per-user .mkv/.mp4 playback and
echo File Explorer video thumbnails.
echo Keep this folder in a permanent location such as C:\VFGPlayer.
pause

set "ERR=64-bit Python 3.12+ not found on PATH. Install Python 3.12+ x64 with Tcl/Tk and PATH enabled."
where python >nul 2>nul || goto fail

set "ERR=64-bit Python 3.12+ with pythonw.exe and Tcl/Tk (tkinter) is required."
python -c "import os, shutil, struct, sys, tkinter; assert sys.version_info >= (3, 12) and struct.calcsize('P') == 8, sys.version; pw = os.path.join(os.path.dirname(sys.executable), 'pythonw.exe'); assert os.path.exists(pw) or shutil.which('pythonw.exe'), 'pythonw.exe missing'" || goto fail

set "ERR=Failed to install nvidia-vfx==0.2.1.0 from NVIDIA PyPI."
python -c "import nvvfx" >nul 2>nul || python -m pip install "nvidia-vfx==0.2.1.0" --extra-index-url https://pypi.nvidia.com/ || goto fail

set "ERR=Failed to install vapoursynth."
python -c "import vapoursynth" >nul 2>nul || python -m pip install vapoursynth || goto fail

set "ERR=Failed to install PyTorch with CUDA support."
python -c "import torch" >nul 2>nul || python -m pip install "torch" --index-url https://download.pytorch.org/whl/cu128 || goto fail

set "ERR=Failed to install numpy."
python -c "import numpy" >nul 2>nul || python -m pip install numpy || goto fail

set "ERR=Failed to install av (PyAV)."
python -c "import av" >nul 2>nul || python -m pip install av || goto fail

set "ERR=Isolated import, CUDA availability, or vsscript.dll check failed."
python -I -c "import sys; sys.path.insert(0, '.'); import nvvfx, vapoursynth, torch, numpy, av, ipc, player; assert torch.cuda.is_available(), 'PyTorch CUDA is not available (CPU-only torch or missing NVIDIA driver)'; assert player.find_vsscript(), 'vsscript.dll not found in Python site-packages'" || goto fail

set "ERR=Automated tests failed."
python -I movie.vpy test || goto fail
python -I check.py || goto fail
python -I test_player.py || goto fail

set "CSC=%SystemRoot%\Microsoft.NET\Framework64\v4.0.30319\csc.exe"
set "ERR=.NET Framework 4.x x64 compiler not found at %CSC%."
if not exist "%CSC%" goto fail

set "ERR=Failed to compile VFGPlayer.exe."
"%CSC%" /nologo /target:winexe /platform:x64 /out:VFGPlayer.exe /reference:System.Windows.Forms.dll Launcher.cs || goto fail

set "ERR=Player setup, smoke test, or registry registration failed."
python -I player.py setup || goto fail

echo.
echo Setup complete. File Explorer video thumbnails are registered (press F5 in Explorer to refresh).
echo You can run Register.cmd later to re-register or change settings without re-running full setup.
exit /b 0

:fail
echo.
if defined ERR echo %ERR%
echo Setup stopped. Check the error above and setup.log if present.
pause
exit /b 1
