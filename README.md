# VFGPlayer-Windows

Double-click movie playback on Windows 11 x64 using [mpv](https://mpv.io/), [VapourSynth](https://www.vapoursynth.com/), and [NVIDIA Maxine Video Frame Generation (`nvidia-vfx`)](https://docs.nvidia.com/maxine/vfx-python/latest/api.html).

After a one-time per-user setup, double-clicking a compatible local `.mkv` or `.mp4` in File Explorer opens a single `mpv` window with audio, subtitles, seeking, and frame interpolation to 60 or 120 fps. Incompatible files fall back to standard `mpv` playback with a brief OSD reason. Original video files are never modified.

> **Status** - Windows prototype. Short headless 1080p playback checks passed on an RTX 4070 SUPER. Sustained display performance, HDR appearance, A/V sync and Explorer integration require separate validation.

## How It Works

```text
File Explorer (.mkv / .mp4)
  └─ VFGPlayer.exe (Launcher.cs)
       └─ pythonw.exe -I player.py play "<path>"
            ├─ Inspects stream with PyAV (sampled progressive YUV, timing and color metadata)
            ├─ Eligible     → mpv (--hwdec=nvdec-copy,auto-copy, --vf=vapoursynth=file=movie.vpy) → Maxine VFG on CUDA
            └─ Ineligible   → mpv at original frame rate + OSD explanation
```

- **Target frame rates:** `60 fps` (default, `MEDIUM` quality) or `120 fps`; `24000/1001` maps to `59.94` or `119.88`.
- **Quality modes:** `LOW`, `MEDIUM`, `HIGH`.
- **Eligibility** - One progressive, even-sized YUV video stream with supported timing and color metadata. See [eligibility and fallback](VFGPlayer/START-HERE.md#eligibility-and-fallback).
- **Windows integration:** Registers per-user `HKCU` entries (`RegisteredApplications`, `Capabilities`, `VFGPlayer.Movie.1`, `OpenWithProgids`) without modifying `UserChoice`.

## Repository Structure

| Path | Description |
| --- | --- |
| [VFGPlayer/Launcher.cs](VFGPlayer/Launcher.cs) | WinForms launcher compiled to `VFGPlayer.exe` with .NET Framework `csc.exe` |
| [VFGPlayer/player.py](VFGPlayer/player.py) | Preferences UI (Tkinter), PyAV eligibility probe, `mpv` command builder, and `HKCU` registry setup |
| [VFGPlayer/movie.vpy](VFGPlayer/movie.vpy) | VapourSynth frame-scheduling graph and `nvvfx.VideoFrameGeneration` CUDA engine |
| [VFGPlayer/Setup.cmd](VFGPlayer/Setup.cmd) | Checks the selected Python installation, installs missing packages, runs checks, compiles `VFGPlayer.exe`, and launches setup |
| [VFGPlayer/Remove.cmd](VFGPlayer/Remove.cmd) | Removes this installation's per-user registry entries |
| [VFGPlayer/START-HERE.md](VFGPlayer/START-HERE.md) | Detailed installation, usage, and troubleshooting guide |
| [VFGPlayer/check.py](VFGPlayer/check.py) | Mock VapourSynth graph indexing verification |
| [VFGPlayer/test_player.py](VFGPlayer/test_player.py) | Unit tests for classification, command generation, and simulated smoke gate |
| [VFG-Player-Design.docx](VFG-Player-Design.docx) | Engineering design proposal and release acceptance criteria |

## Prerequisites

- Windows 11 x64 with a current NVIDIA driver and RTX GPU
- [Python 3.12+ x64](https://www.python.org/downloads/windows/) with `python` on PATH and Tcl/Tk
- A 64-bit [mpv](https://mpv.io/installation/) build with VapourSynth support (verify with `mpv --no-config --vf=help`)
- Windows .NET Framework 4.x x64 compiler (`csc.exe`, included with Windows)

## Quick Start

1. Place `VFGPlayer/` in a permanent writable folder (or place a portable `mpv` distribution inside `VFGPlayer\mpv\`).
2. Run `VFGPlayer\Setup.cmd`. It checks the Python on PATH, installs missing packages into that installation, writes its path to `runtime.txt`, compiles the launcher and offers a 720p smoke test before registration.
3. In **Windows Settings → Apps → Default apps**, select **VFG Player** for `.mkv` and `.mp4` (or use **Open with → Choose another app**).
4. Launch `VFGPlayer.exe` with no arguments to change target frame rate or quality for future launches.

To uninstall, reassign `.mkv`/`.mp4` in Windows Default apps, run `VFGPlayer\Remove.cmd`, and delete the folder.

## Development Checks

From `VFGPlayer/`:

```powershell
python -I movie.vpy test
python -I check.py
python -I test_player.py
# Optional after setup, with ffmpeg on PATH
python -I test_gpu.py
```

After setup completes, benchmark raw GPU inference (mean/p50/p95/p99 ms, including clone and sync):

```powershell
python.exe -I movie.vpy bench 1280 720 MEDIUM
python.exe -I movie.vpy bench 1920 1080 MEDIUM
```

The optional integration test creates temporary 1080p clips and checks real mpv IPC, generated frames and playback through the end of each clip. It uses a null video output. For release qualification, follow the design document's ten-minute display, sync, seek and recovery tests on each target profile.

## License

See [LICENSE](LICENSE). No binaries, NVIDIA SDK files, or sample videos are bundled in this repository.
