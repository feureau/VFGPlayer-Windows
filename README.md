# VFGPlayer-Windows

[Documentation hub](docs/README.md) · [Windows player](docs/player.md) · [Native CUDA](docs/native-cuda.md) · [Resolve plugin](docs/resolve.md) · [Tests](docs/testing.md)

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
- **A/V sync & seeking:** `mpv` runs with `--video-sync=display-resample`, `--initial-audio-sync=yes`, `--hr-seek=yes`, `--audio-stream-silence=yes`, `--framedrop=vo`, and `--hwdec=auto-copy`, while `movie.vpy` preserves real per-frame durations (`_DurationNum`/`_DurationDen`) and reuses a persistent CUDA `Engine` singleton across seeks.
- **Configurable audio delay:** `Audio delay (ms)` (`audio_delay_ms` in `%LOCALAPPDATA%\VFGPlayer\preferences.json`, e.g. `-300` ms) lets you compensate for any constant pipeline or display audio offset during filtered playback.
- **Adaptive step-down & recovery:** `ipc.py` monitors `mpv` over a bounded Windows named pipe; if dropped frames exceed 1% across two consecutive 10-second windows, it automatically steps down `120 → 60 → original` at the current timestamp (without altering saved preferences) and recovers cleanly if the filter fails.
- **Preferences & logs:** Settings are saved in `%LOCALAPPDATA%\VFGPlayer\preferences.json`; diagnostics and rolling performance metrics are written to `VFGPlayer/diagnostics.log` (no filenames logged).
- **Windows integration & thumbnails:** `Setup.cmd` and `Register.cmd` register per-user `HKCU` entries (`RegisteredApplications`, `Capabilities`, `VFGPlayer.Movie.1`, `OpenWithProgids`) plus Windows' built-in video thumbnail handler (`IThumbnailProvider` + `PerceivedType = video`) so `.mkv`/`.mp4` thumbnails remain visible in File Explorer when VFG Player is set as default (press `F5` in Explorer to refresh). `Remove.cmd` removes all of these entries.

## Repository Structure

| Path | Description |
| --- | --- |
| [docs/](docs/README.md) | Installation, usage, diagnostics, architecture and testing for all three components |
| [native-cuda/](native-cuda/) | Private mpv build with NVDEC, CUDA frame generation and Vulkan output |
| [VFGPlayer/Launcher.cs](VFGPlayer/Launcher.cs) | WinForms launcher compiled to `VFGPlayer.exe` with .NET Framework `csc.exe` |
| [VFGPlayer/player.py](VFGPlayer/player.py) | Preferences UI (Tkinter), PyAV eligibility probe, `mpv` command builder, and `HKCU` registry setup |
| [VFGPlayer/movie.vpy](VFGPlayer/movie.vpy) | VapourSynth graph, persistent CUDA `Engine` singleton, FP16 GPU `YUV↔RGB`, and `nvvfx.VideoFrameGeneration` |
| [VFGPlayer/ipc.py](VFGPlayer/ipc.py) | Bounded `mpv` named-pipe JSON IPC monitor, recovery, and `120 → 60 → original` step-down controller |
| [VFGPlayer/Setup.cmd](VFGPlayer/Setup.cmd) | Verifies Python/CUDA/tk, installs missing packages into system Python, runs tests, compiles `VFGPlayer.exe`, and launches setup |
| [VFGPlayer/Register.cmd](VFGPlayer/Register.cmd) | Double-clickable script to re-register associations/thumbnails and update preferences |
| [VFGPlayer/Remove.cmd](VFGPlayer/Remove.cmd) | Removes this installation's per-user registry entries |
| [VFGPlayer/START-HERE.md](VFGPlayer/START-HERE.md) | Detailed installation, usage, and troubleshooting guide |
| [VFGPlayer/check.py](VFGPlayer/check.py) | Mock VapourSynth graph indexing verification (`RGB8` & `RGB10A2`) |
| [VFGPlayer/test_player.py](VFGPlayer/test_player.py) | Unit tests for classification, escaping, smoke gate, IPC recovery, and step-down controller |
| [ResolveOFX/](ResolveOFX/) | Native C++17 + CUDA OpenFX plugin (`MaxineVFG.ofx`) for DaVinci Resolve |
| [VFGPlayer-Windows.zip](VFGPlayer-Windows.zip) | Portable source archive containing the 10 `VFGPlayer/` source files |
| [VFG-Player-Design.docx](VFG-Player-Design.docx) | Original engineering design proposal |

## Prerequisites

- Windows 11 x64 with a current NVIDIA driver and RTX 40-series (or newer) GPU
- 64-bit [Python 3.12+ x64](https://www.python.org/downloads/windows/) with Tcl/Tk on `PATH`
- A 64-bit [mpv](https://mpv.io/installation/) build with VapourSynth support (`mpv --no-config --vf=help`)
- Windows .NET Framework 4.x x64 compiler (`csc.exe`, included with Windows)

## Quick Start

1. Place `VFGPlayer/` in a permanent writable folder (or place a portable `mpv` distribution inside `VFGPlayer\mpv\`).
2. Run `VFGPlayer\Setup.cmd`. It validates and sets up everything end-to-end:
   - Verifies 64-bit Python 3.12+ on `PATH`, `pythonw.exe`, and `tkinter`.
   - Installs missing packages into system Python (`nvidia-vfx==0.2.1.0` from `https://pypi.nvidia.com/`, `vapoursynth`, and any missing `torch`/`numpy`/`av`) without using a `.venv` or downgrading an existing `torch` installation.
   - Verifies `torch.cuda.is_available()`, `vsscript.dll` discovery, and `csc.exe`, then runs `movie.vpy test`, `check.py`, and `test_player.py`.
   - Compiles `VFGPlayer.exe`, checks `mpv --no-config --vf=help` for `vapoursynth` support, runs a 720p smoke test through `mpv` and Maxine, and registers per-user `.mkv`/`.mp4` associations and File Explorer video thumbnails (`IThumbnailProvider` + `PerceivedType = video`).
3. In **Windows Settings → Apps → Default apps**, select **VFG Player** for `.mkv` and `.mp4` (or use **Open with → Choose another app → VFG Player → Always**). Press `F5` in File Explorer if thumbnails need a refresh.
4. Launch `VFGPlayer.exe` with no arguments (or double-click `VFGPlayer\Register.cmd`) to change target frame rate, quality, or `Audio delay (ms)`, or to re-register associations and thumbnails without re-running full setup.

To uninstall, reassign `.mkv`/`.mp4` in Windows Default apps, run `VFGPlayer\Remove.cmd`, and delete the folder.

## Troubleshooting

- **Live playback stats:** Press `i` in `mpv` to inspect estimated fps, display refresh rate, `A-V` sync offset, and dropped frames.
- **Constant audio lead/lag:** Open `VFGPlayer.exe` with no file (or run `VFGPlayer\Register.cmd`) and adjust `Audio delay (ms)` (for example `-300` if audio trails video by ~300 ms).
- **Setup or runtime logs:** Check `VFGPlayer\setup.log` for smoke-test output and `VFGPlayer\diagnostics.log` for startup times, fallback reasons, step-down events, and rolling GPU performance (no filenames are logged).
- **Missing VapourSynth or CUDA:** Run `mpv --no-config --vf=help` to confirm `vapoursynth` is listed, and verify a CUDA-enabled PyTorch build and current NVIDIA driver are installed (`torch.cuda.is_available()` must be `True`).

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
