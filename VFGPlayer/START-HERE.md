# VFG Player for Windows 11 x64

Double-click a local MKV or MP4 to play it in mpv. The free-standing launcher selects the filter, keeps your preferences and leaves the original file untouched. This is a source package with a local build step. No binaries, NVIDIA files or video files are bundled.

## One-time installation

1. Install current NVIDIA drivers, [Python 3.12 x64](https://www.python.org/downloads/windows/) with the py launcher and Tcl/Tk, and a recent [64-bit mpv build](https://mpv.io/installation/) with VapourSynth support. The Windows .NET Framework 4.x compiler must be present. Use a normal Windows account.
2. Extract the whole folder to a permanent writable location such as C:\VFGPlayer. Keep mpv's complete distribution in the mpv subfolder with mpv.exe directly inside it, or select mpv.exe when prompted. Setup also checks PATH.
3. Double-click Setup.cmd. It downloads several GB of Python dependencies from PyPI and the PyTorch CUDA index to a private .venv and builds VFGPlayer.exe locally. The initial download and model load may take several minutes. Leave the setup window open.
4. Choose 60 and MEDIUM first. Select Test and register. Setup creates a temporary 720p Y4M movie, plays eight outputs through mpv without a window, and requires the filter to confirm that it produced a generated frame. This tests integration, not sustained speed. A failure stops registration. Read setup.log in this folder and the setup window for details.
5. In Windows Settings > Apps > Default apps choose VFG Player for .mkv and .mp4. Alternatively right-click each kind of file > Open with > Choose another app > VFG Player > Always. Browse to VFGPlayer.exe if necessary. To test first, choose Just once. Windows retains the final choice of defaults.

Do not move this folder after setup. To change locations remove the registration and repeat the installation from a fresh copy. Do not install over a previous manual virtual environment.

## Everyday use

- Double-click the movie. The opening message reports the requested frame rate or why playback is using original frames. Press i to check statistics and dropped frames. The target label does not measure actual display throughput.
- Double-click VFGPlayer.exe without a movie to save a new quality or target for subsequent launches. Drag a single movie onto the executable to play without changing defaults.
- Space pauses, arrow keys seek, F switches fullscreen and Q quits. Subtitles and audio stay under mpv control. For 120 fps, enable a 120 Hz or faster Windows display mode.
- mpv runs with isolated settings. Your existing mpv.conf and user scripts are skipped. No global environment variables are changed. Each launch creates a new player process. Each seek may reload the GPU model.
- Use File Explorer for each new movie. Opening another file inside an already running mpv window bypasses the launcher check.

## Eligibility and fallback

The initial probe checks up to 24 pictures from one video stream. Progressive even-sized YUV420P 8-bit SDR at 24 or 24000/1001 fps is eligible. The fractional rate maps to 59.94 or 119.88. Missing HD color tags are treated as limited Rec.709. Unknown SD matrices, HDR signaling, 10-bit HEVC, irregular sampled timestamps and additional video tracks including cover art can trigger ordinary playback. Sampling cannot detect later VFR changes, mixed content or incorrect metadata. For files you know to be incompatible use ordinary mpv.

The app keeps native dimensions. CPU color conversion and GPU readback can limit performance. Try LOW or 60 if frames drop. If filtered mpv exits with a nonzero status, the launcher offers an unfiltered retry from the beginning. An in-player filter failure that mpv silently bypasses will not necessarily trigger a retry. Slow startup is possible because the filter loads Python, CUDA and the model for each movie.

## Troubleshooting and removal

- Check mpv --no-config --vf=help for vapoursynth. A build lacking it cannot run this filter. Use an up-to-date mpv that reads VSSCRIPT_PATH. Avoid competing portable Python runtimes.
- If setup fails, check setup.log and run .venv\Scripts\python.exe movie.vpy bench 1280 720 MEDIUM from the extracted folder. If that passes but mpv fails, inspect the mpv build and embedded Python DLLs. Rerun Setup.cmd after fixing the fault.
- Reassign the two extensions to your preferred player in Windows first. Close the player. Run Remove.cmd in the installation folder to delete this copy's per-user registration. Delete the folder to remove the virtual environment and generated files. The uninstall script leaves the Windows default choice to you.

## Implementation and validation

Launcher.cs forwards a local file to player.py via pythonw.exe. No shell evaluates the file name. player.py probes via PyAV and sets process-local options for mpv. movie.vpy implements the two-source-frame temporal filter. Registration uses HKCU Software\RegisteredApplications, Software\VFGPlayer\Capabilities, a ProgID and extension OpenWithProgids. No UserChoice values are written.

The scheduling tests, mock graph and simulated launcher tests passed during development. Windows compilation, GPU inference, real media probing, playback, and shell registration were not run on the development host. Run python test_player.py from the extracted folder to test the classifier and simulated launch gate. This package does not include a signature or a prebuilt installer.

References: [mpv](https://mpv.io/manual/stable/), [Maxine Python](https://docs.nvidia.com/maxine/vfx-python/latest/api.html), [VapourSynth](https://www.vapoursynth.com/doc/installation.html), [Windows defaults](https://learn.microsoft.com/en-us/windows/apps/develop/windows-integration/default-apps-platform).
