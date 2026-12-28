# VFG Player for Windows 11 x64

[Documentation](README.md) · [Source](../VFGPlayer/) · [Test commands](testing.md)

Run the commands below from `VFGPlayer` in the checkout.

Double-click a local MKV or MP4 to play it in mpv with NVIDIA Maxine Video Frame Generation. The launcher selects the filter, keeps your preferences in `%LOCALAPPDATA%\VFGPlayer\preferences.json`, and leaves the original file untouched. Setup builds the launcher locally. The package excludes executables, NVIDIA runtimes and video files.

## One-time installation

1. Install current NVIDIA drivers (RTX 40-series or newer), 64-bit [Python 3.12+ x64](https://www.python.org/downloads/windows/) with Tcl/Tk on `PATH`, and a recent [64-bit mpv build](https://mpv.io/installation/) with VapourSynth support. The Windows .NET Framework 4.x compiler (`csc.exe`) must be present.
2. Extract the whole folder to a permanent writable location such as `C:\VFGPlayer`. Keep mpv's complete distribution in the `mpv` subfolder with `mpv.exe` directly inside it, or select `mpv.exe` when prompted (setup also checks `PATH`).
3. Double-click `Setup.cmd`. It verifies 64-bit Python 3.12+ (`pythonw.exe`, `tkinter`, and CUDA), installs missing dependencies (`nvidia-vfx==0.2.1.0` from `https://pypi.nvidia.com/`, `vapoursynth`, and any missing `torch`/`numpy`/`av`) into system Python without downgrading existing `torch`, runs automated tests, and builds `VFGPlayer.exe` locally.
4. Choose `60` or `120` fps, `MEDIUM`, `LOW` or `HIGH` quality, and optional `Audio delay (ms)`, then select **Test and register**. Setup runs a 720p Y4M clip through `mpv` and Maxine and requires the filter to confirm a generated frame before registering per-user file associations and File Explorer video thumbnails (`IThumbnailProvider` + `PerceivedType = video`). Read `setup.log` in this folder if setup fails.
5. In **Windows Settings → Apps → Default apps**, choose **VFG Player** for `.mkv` and `.mp4` (or right-click a file → **Open with → Choose another app → VFG Player → Always**). Press `F5` in File Explorer if thumbnails need a refresh.
6. To re-register file associations/thumbnails or adjust preferences (`Target frame rate`, `Model`, `Audio delay (ms)`) later without re-running full setup, double-click `Register.cmd`.

Do not move this folder after setup. To change locations, run `Remove.cmd`, move the folder, and re-run `Setup.cmd`.

## Everyday use

- Double-click a movie or drag it onto `VFGPlayer.exe`. The OSD reports `Starting Maxine…` → `Maxine active · <target> fps target · <quality> · <8-bit|10-bit>`, or why playback fell back to original frames. Press `i` in `mpv` to inspect frame rate, display refresh, and dropped frames.
- Double-click `VFGPlayer.exe` with no movie (or run `Register.cmd`) to change target frame rate, quality, or audio delay for future launches.
- Inputs larger than `1920×1080` (such as 4K) are downscaled proportionally on GPU to fit within 1080p before Maxine interpolation.
- `Space` pauses, arrow keys seek, `F` switches fullscreen, and `Q` quits. Subtitles and audio stay under `mpv` control (`--video-sync=display-resample`).
- If frame drops exceed 1% across two consecutive 10-second windows, `ipc.py` automatically steps down `120 → 60 → original` at your current timestamp without changing saved preferences.

## Eligibility and fallback

The probe inspects the first 24 frames (plus a mid-file check on long seekable clips) from a single video stream:
- **8-bit (`RGB8`):** `yuv420p`, `yuv422p`, `yuv444p`, `yuvj*`
- **10/12-bit (`RGB10A2`):** `yuv420p10le`, `yuv422p10le`, `yuv444p10le`, `yuv420p12le`, `yuv422p12le`, `yuv444p12le`, `p010le` (including SDR Rec.709/601 and HDR10 PQ / HLG BT.2020)
- **Frame rate:** Constant frame rate (`24`, `24000/1001`, `25`, `30000/1001`, `30`, etc.) strictly below the target rate, with progressive even-sized frames and consistent color/resolution.

## Troubleshooting and removal

- Check `mpv --no-config --vf=help` for `vapoursynth`. A build lacking it cannot run this filter.
- Check `diagnostics.log` in this folder for startup times, fallback reasons, step-down events, and rolling GPU performance (no filenames are logged).
- Run `python -I movie.vpy test`, `python -I check.py`, and `python -I test_player.py` from this folder to run automated checks.
- To uninstall, reassign `.mkv` and `.mp4` in Windows Default apps, close `mpv`, run `Remove.cmd`, and delete the folder.

References: [mpv](https://mpv.io/manual/stable/), [Maxine Python](https://docs.nvidia.com/maxine/vfx-python/latest/api.html), [VapourSynth](https://www.vapoursynth.com/doc/installation.html), [Windows defaults](https://learn.microsoft.com/en-us/windows/apps/develop/windows-integration/default-apps-platform).

## Preferences and troubleshooting

| Item | Meaning |
| --- | --- |
| `target` | Integer 60 or 120. Rates with denominator 1001 use the matching fractional target. |
| `quality` | `LOW`, `MEDIUM` or `HIGH`. Start with Medium and check playback statistics. |
| `audio_delay_ms` | Signed milliseconds for filtered playback. A negative value advances audio. Start at zero and adjust only a constant offset. |
| `max_width`, `max_height` | Advanced configuration keys read by the launcher, defaulting to 1920 and 1080. |
| `setup.log` | Setup output in the player directory. Start here for package, compiler or registration failures. |
| `diagnostics.log` | Runtime events in the player directory. Check whether the filter started and why the controller reduced the rate. |

Use [Register.cmd](../VFGPlayer/Register.cmd) to save changes. If playback starts at the source rate immediately, check the probe reason and target. A rate change during a movie usually points to dropped frames or a filter failure. Start with 60 fps and Low to isolate throughput. If audio drifts progressively, inspect frame drops and display synchronization before adjusting delay.

Setup uses the Python installation selected by `PATH`. To check that environment, run the following in the player folder.

```powershell
Get-Command python, mpv -ErrorAction SilentlyContinue
python -I -c "import sys, torch, av, vapoursynth, nvvfx, tkinter; print(sys.executable, torch.cuda.is_available())"
mpv --no-config --vf=help | Select-String vapoursynth
```

Use the complete path to the configured mpv executable if it is outside `PATH`. Registration writes per-user entries under `HKCU`, including `RegisteredApplications`, `Capabilities`, `VFGPlayer.Movie.1` and `OpenWithProgids`. Windows still controls the default app choice. [Remove.cmd](../VFGPlayer/Remove.cmd) handles registration cleanup. Python packages installed into a shared interpreter remain installed.
