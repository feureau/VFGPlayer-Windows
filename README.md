# VFGPlayer-Windows

Double-click movie playback on Windows 11 x64 using [mpv](https://mpv.io/), [VapourSynth](https://www.vapoursynth.com/), and [NVIDIA Maxine Video Frame Generation (`nvidia-vfx`)](https://docs.nvidia.com/maxine/vfx-python/latest/api.html).

Double-clicking or dragging a compatible local `.mkv` or `.mp4` onto `VFGPlayer.exe` opens `mpv` with audio, subtitles, seeking, and Maxine frame interpolation to `60` or `120` fps. Incompatible files fall back to standard `mpv` playback with an OSD reason. Original video files are never modified.

## How It Works

```text
File Explorer (.mkv / .mp4)
  └─ VFGPlayer.exe (Launcher.cs)
       └─ pythonw.exe -I player.py play "<path>"
            ├─ Inspects stream with PyAV (opening + mid-file check, 8/10/12-bit SDR & HDR10/HLG)
            ├─ Eligible     → mpv (--hwdec=auto-copy, --video-sync=display-resample, --vf=vapoursynth)
            │                   └─ movie.vpy (persistent Engine singleton, FP16 GPU YUV↔RGB + 1080p downscale → Maxine VFG)
            │                   └─ ipc.py (live OSD status, bounded IPC, auto 120 → 60 → original step-down & recovery)
            └─ Ineligible   → mpv at original frame rate + OSD explanation
```

- **Target frame rates:** `60` or `120` fps (`24000/1001` / `30000/1001` preserve NTSC `1000/1001` cadence); supports dynamic CFR inputs (`24`, `23.976`, `25`, `29.97`, `30`, etc.).
- **Formats:** 8-bit (`yuv420p`, `yuv422p`, `yuv444p`, `yuvj*` → `RGB8`) and 10/12-bit (`yuv420p10le`, `yuv422p10le`, `yuv444p10le`, `yuv420p12le`, `p010le` → `RGB10A2`, including SDR and HDR10 PQ / HLG BT.2020).
- **1080p GPU downscaling:** Sources larger than `1920×1080` (such as 4K) are downscaled proportionally on CUDA before Maxine interpolation.
- **Preferences & logs:** Settings are saved in `%LOCALAPPDATA%\VFGPlayer\preferences.json`; diagnostics and rolling performance metrics are written to `VFGPlayer/diagnostics.log` (no filenames logged).
- **Windows integration:** Registers per-user `HKCU` entries (`RegisteredApplications`, `Capabilities`, `VFGPlayer.Movie.1`, `OpenWithProgids`) without modifying `UserChoice`.

## Repository Structure

| Path | Description |
| --- | --- |
| [VFGPlayer/Launcher.cs](VFGPlayer/Launcher.cs) | WinForms launcher compiled to `VFGPlayer.exe` with .NET Framework `csc.exe` |
| [VFGPlayer/player.py](VFGPlayer/player.py) | Preferences UI (Tkinter), PyAV eligibility probe, `mpv` command builder, and `HKCU` registry setup |
| [VFGPlayer/movie.vpy](VFGPlayer/movie.vpy) | VapourSynth graph, persistent CUDA `Engine` singleton, FP16 GPU `YUV↔RGB`, and `nvvfx.VideoFrameGeneration` |
| [VFGPlayer/ipc.py](VFGPlayer/ipc.py) | Bounded `mpv` named-pipe JSON IPC monitor, recovery, and `120 → 60 → original` step-down controller |
| [VFGPlayer/Setup.cmd](VFGPlayer/Setup.cmd) | Installs missing packages into system Python, runs tests, compiles `VFGPlayer.exe`, and launches setup |
| [VFGPlayer/Remove.cmd](VFGPlayer/Remove.cmd) | Removes this installation's per-user registry entries |
| [VFGPlayer/START-HERE.md](VFGPlayer/START-HERE.md) | Detailed installation, usage, and troubleshooting guide |
| [VFGPlayer/check.py](VFGPlayer/check.py) | Mock VapourSynth graph indexing verification (`RGB8` & `RGB10A2`) |
| [VFGPlayer/test_player.py](VFGPlayer/test_player.py) | Unit tests for classification, escaping, smoke gate, IPC recovery, and step-down controller |
| [VFG-Player-Design.docx](VFG-Player-Design.docx) | Original engineering design proposal |

## Prerequisites

- Windows 11 x64 with a current NVIDIA driver and RTX 40-series (or newer) GPU
- 64-bit [Python 3.12+ x64](https://www.python.org/downloads/windows/) with Tcl/Tk on `PATH`
- A 64-bit [mpv](https://mpv.io/installation/) build with VapourSynth support (`mpv --no-config --vf=help`)
- Windows .NET Framework 4.x x64 compiler (`csc.exe`, included with Windows)

## Quick Start

1. Place `VFGPlayer/` in a permanent writable folder (or place a portable `mpv` distribution inside `VFGPlayer\mpv\`).
2. Run `VFGPlayer\Setup.cmd`. It installs missing packages (`nvidia-vfx==0.2.1.0` from `https://pypi.nvidia.com/`, `vapoursynth`, and any missing `torch`/`numpy`/`av`) into system Python without downgrading existing `torch`, runs automated tests, compiles `VFGPlayer.exe`, runs a 720p smoke test through `mpv` and Maxine, and offers per-user registration.
3. In **Windows Settings → Apps → Default apps**, select **VFG Player** for `.mkv` and `.mp4` (or use **Open with → Choose another app**).
4. Launch `VFGPlayer.exe` with no arguments to change target frame rate or quality for future launches.

To uninstall, reassign `.mkv`/`.mp4` in Windows Default apps, run `VFGPlayer\Remove.cmd`, and delete the folder.

## Development Checks

From `VFGPlayer/`:

```powershell
python -I movie.vpy test
python -I check.py
python -I test_player.py
```

Benchmark raw GPU inference (mean/p50/p95/p99 ms, including clone and sync):

```powershell
python -I movie.vpy bench 1280 720 MEDIUM
python -I movie.vpy bench 1920 1080 MEDIUM RGB10A2
```

## License

See [LICENSE](LICENSE). No binaries, NVIDIA SDK files, or sample videos are bundled in this repository.
