# VFGPlayer-Windows

Double-click movie playback on Windows 11 x64 using [mpv](https://mpv.io/), [VapourSynth](https://www.vapoursynth.com/), and [NVIDIA Maxine Video Frame Generation (`nvidia-vfx`)](https://docs.nvidia.com/maxine/vfx-python/latest/api.html).

After a one-time per-user setup, double-clicking a compatible local `.mkv` or `.mp4` in File Explorer opens a single `mpv` window with audio, subtitles, seeking, and frame interpolation to 60 or 120 fps. Incompatible files fall back to standard `mpv` playback with a brief OSD reason. Original video files are never modified.

> **Status:** Early source prototype. Scheduling, mock graph, and simulated launcher tests pass; Windows compilation, Explorer registration, real media probing, and GPU playback benchmarks are still unverified. See [VFGPlayer/START-HERE.md](VFGPlayer/START-HERE.md) and [VFG-Player-Design.docx](VFG-Player-Design.docx) for full details.

## How It Works

```text
File Explorer (.mkv / .mp4)
  └─ VFGPlayer.exe (Launcher.cs)
       └─ .venv\Scripts\pythonw.exe -I player.py play "<path>"
            ├─ Inspects stream with PyAV (24 / 24000/1001 fps, progressive 8-bit yuv420p SDR)
            ├─ Eligible     → mpv (--hwdec=no, --vf=vapoursynth=file=movie.vpy) → Maxine VFG on CUDA
            └─ Ineligible   → mpv at original frame rate + OSD explanation
```

- **Target frame rates:** `60 fps` (default, `MEDIUM` quality) or `120 fps`; `24000/1001` maps to `59.94` or `119.88`.
- **Quality modes:** `LOW`, `MEDIUM`, `HIGH`.
- **Eligibility:** Single video stream, progressive even-sized `yuv420p` (8-bit SDR), Rec.709-compatible limited range, constant `24` or `24000/1001` fps (sampled across the first 24 frames with a 2 ms tolerance).
- **Windows integration:** Registers per-user `HKCU` entries (`RegisteredApplications`, `Capabilities`, `VFGPlayer.Movie.1`, `OpenWithProgids`) without modifying `UserChoice`.

## Repository Structure

| Path | Description |
| --- | --- |
| [VFGPlayer/Launcher.cs](VFGPlayer/Launcher.cs) | WinForms launcher compiled to `VFGPlayer.exe` with .NET Framework `csc.exe` |
| [VFGPlayer/player.py](VFGPlayer/player.py) | Preferences UI (Tkinter), PyAV eligibility probe, `mpv` command builder, and `HKCU` registry setup |
| [VFGPlayer/movie.vpy](VFGPlayer/movie.vpy) | VapourSynth frame-scheduling graph and `nvvfx.VideoFrameGeneration` CUDA engine |
| [VFGPlayer/Setup.cmd](VFGPlayer/Setup.cmd) | Creates `.venv`, installs dependencies, runs checks, compiles `VFGPlayer.exe`, and launches setup |
| [VFGPlayer/Remove.cmd](VFGPlayer/Remove.cmd) | Removes this installation's per-user registry entries |
| [VFGPlayer/START-HERE.md](VFGPlayer/START-HERE.md) | Detailed installation, usage, and troubleshooting guide |
| [VFGPlayer/check.py](VFGPlayer/check.py) | Mock VapourSynth graph indexing verification |
| [VFGPlayer/test_player.py](VFGPlayer/test_player.py) | Unit tests for classification, command generation, and simulated smoke gate |
| [VFG-Player-Design.docx](VFG-Player-Design.docx) | Engineering design proposal and release acceptance criteria |

## Prerequisites

- Windows 11 x64 with a current NVIDIA driver and RTX GPU
- [Python 3.12 x64](https://www.python.org/downloads/windows/) with the `py` launcher and Tcl/Tk
- A 64-bit [mpv](https://mpv.io/installation/) build with VapourSynth support (verify with `mpv --no-config --vf=help`)
- Windows .NET Framework 4.x x64 compiler (`csc.exe`, included with Windows)

## Quick Start

1. Place `VFGPlayer/` in a permanent writable folder (or place a portable `mpv` distribution inside `VFGPlayer\mpv\`).
2. Run `VFGPlayer\Setup.cmd`. It creates a private `.venv`, installs `torch==2.11.0+cu128`, `nvidia-vfx==0.2.1.0`, `numpy`, `vapoursynth`, and `av`, compiles `VFGPlayer.exe`, runs a 720p smoke test through `mpv` and Maxine, and offers per-user registration.
3. In **Windows Settings → Apps → Default apps**, select **VFG Player** for `.mkv` and `.mp4` (or use **Open with → Choose another app**).
4. Launch `VFGPlayer.exe` with no arguments to change target frame rate or quality for future launches.

To uninstall, reassign `.mkv`/`.mp4` in Windows Default apps, run `VFGPlayer\Remove.cmd`, and delete the folder.

## Development Checks

From `VFGPlayer/`:

```powershell
python -I movie.vpy test
python -I check.py
python test_player.py
```

After setup completes, benchmark raw GPU inference (mean/p50/p95/p99 ms, including clone and sync):

```powershell
.venv\Scripts\python.exe -I movie.vpy bench 1280 720 MEDIUM
.venv\Scripts\python.exe -I movie.vpy bench 1920 1080 MEDIUM
```

## License

See [LICENSE](LICENSE). No binaries, NVIDIA SDK files, or sample videos are bundled in this repository.
