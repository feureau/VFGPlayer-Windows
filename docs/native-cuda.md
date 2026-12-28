# VFG Native CUDA for Windows

[Documentation](README.md) · [Source](../native-cuda/) · [Test commands](testing.md)

Run the commands below from `native-cuda` in the checkout.

Double-click **VFGNative.exe** to pick a local movie, drag a file onto the executable, or use PowerShell from this directory.

```powershell
.\VFGNative.exe --60 --medium "D:\Movies\example.mkv"
.\VFGNative.exe --120 --low "D:\Movies\example.mp4"
```

Keep the matching UCRT libass-9.dll beside the private mpv.exe. An incompatible copy from another FFmpeg installation can cause heap corruption when on-screen messages are cleared. Playback uses display-resample for display synchronization.

The launcher reads target and quality from the existing VFGPlayer preferences when available. Otherwise it uses 60 fps and medium quality. Command-line overrides apply only to that playback. Supported modes are low, medium and high. Space pauses, arrow keys seek, F toggles fullscreen and Q quits. The launcher does not change file associations, user mpv configuration or preferences.

## How it works

This directory builds its own mpv 0.41.0 with a native `vfg_cuda` video filter. It uses the installed FFmpeg shared libraries and the NVIDIA Video Effects runtime. No Python interpreter, PyTorch or VapourSynth is used during playback.

1. NVDEC decodes to CUDA NV12 or P010 surfaces.
2. The filter uses the decoder's CUDA context and holds two timestamped frames. A fused kernel resizes and converts them to RGBA8 or RGB10A2. Two cached endpoint buffers avoid converting the same picture for every intermediate frame.
3. Maxine generates intermediate pictures at explicit phases. CUDA converts the result to the source YUV format in an FFmpeg hardware frame pool. Exact matches pass through unchanged when scaling is unnecessary.
4. mpv presents CUDA surfaces through Vulkan and handles audio, subtitles and seeking. Seeking discards the old cache and recreates the effect.

The filter does not copy decoded video planes through host memory. CUDA synchronization, CPU scheduling, audio, subtitles and graphics interop still have costs. The default output fits within 1920 x 1080, including for 4K sources. The native mpv filter accepts `max-width` and `max-height` overrides. Native 4K interpolation performance has not been qualified.

## Rebuild

Use Windows x64, PowerShell 7, a recent NVIDIA driver, Visual Studio 2022 C++ Build Tools with a Windows SDK, .NET Framework 4.x csc, CUDA nvcc on PATH, Python 3.12+ on PATH with pip, ninja, curl.exe and tar.exe with zstd support. This build targets Ada (sm_89) and was tested with CUDA 13.4 on an RTX 4070 SUPER. Adjust cuda.cmd for other supported GPUs.

The build looks up the installed nvidia-vfx package's libs directory (tested with the existing Windows runtime) and the directory containing ffmpeg.exe. The latter must contain the **shared FFmpeg 8.0 x64 DLLs** avcodec-62, avformat-62, avfilter-11, avutil-60, swresample-6 and swscale-9. A standalone static ffmpeg.exe is insufficient. Keep the runtime directories in place or rebuild after moving them.

```powershell
pwsh -NoProfile -File .\build.ps1
python -I test_player.py
```

The script downloads pinned mpv and FFmpeg sources, Meson and the MSYS2 UCRT64 packages listed in ucrt64.sha256. configure.py registers the filter in a private mpv source tree. Build products, package cache and machine-local paths stay in build/. The executable and build directory are ignored by Git. The binary is for local use. Review upstream licensing for mpv, FFmpeg and NVIDIA components before redistribution.

The optional tests use FFmpeg with libx264, hevc_nvenc and hevc_metadata, open small Vulkan windows and discard audio. They check synthetic NV12 and P010 results, 24 to 60 fps, 23.976 to 119.88 fps with 4K to 1080p scaling, PQ signaling, EOF and software-decoder bypass. The standalone engine test reads back one sample per output for verification.

## Diagnostics and limitations

To capture a private diagnostic log, use the following in a new PowerShell session. The log may contain local paths.

```powershell
$libs, $ff = Get-Content .\build\runtime.txt
$env:Path = "$libs;$pwd\build\deps\ucrt64\bin;$ff;$env:Path"
.\build\mpv\mpv.exe --no-config --gpu-api=vulkan --vo=gpu-next --hwdec=nvdec --vf=vfg_cuda=target=120:quality=medium --log-file=build\playback.log -- "D:\Movies\example.mkv"
```

Look for `First Maxine frame generated on CUDA`, the output pixel format and the generated-frame count. The target is a scheduling rate, not a measured display rate. Software frames, unsupported formats, detected discontinuities and effect initialization failures bypass the filter. A Vulkan initialization failure may require the original player. The native launcher does not yet implement the original launcher's adaptive step-down, watchdog or registration UI. Lua scripts and the Lua on-screen controller are disabled. HDR appearance, long-run dropped frames, subtitle behavior and A/V sync still require viewing tests.


## Build and runtime checklist

1. Run `Get-Command nvcc, ffmpeg, python, ninja, curl.exe, tar.exe`. Inspect the directory containing the selected FFmpeg executable for the required DLLs.
2. Verify that `python -I -c "import nvvfx; print(nvvfx.__file__)"` points to an installation whose `libs` folder includes `nvVFXVideoFrameGeneration.dll`.
3. Run [build.ps1](../native-cuda/build.ps1) in PowerShell 7. The build records the VFX and FFmpeg locations in `build\runtime.txt`. Keep the generated `build` tree alongside `VFGNative.exe`.
4. Run the [native integration test](../native-cuda/test_player.py) before testing movies. If startup fails after a move, rebuild against the current paths. Compare the private `libass-9.dll` with `build\deps\ucrt64\bin\libass-9.dll` if subtitle or OSD updates cause crashes.

The private filter can also be configured directly. After preparing the runtime path as shown above, try `--vf=vfg_cuda=target=60:quality=medium:max-width=1920:max-height=1080`. Use the [filter source](../native-cuda/vf_vfg_cuda.c) for the current option definitions. A build for a different GPU may need changes to [cuda.cmd](../native-cuda/cuda.cmd).
