# Tests, benchmarks and release checks

[Documentation](README.md) · [Architecture](architecture.md) · [Resolve diagnostics](diagnostics.md)

Run each block from its component directory. GPU tests need a Windows session with access to the NVIDIA runtime. These instructions describe what to run and what to check.

## VFGPlayer

After [setup](player.md), run from `VFGPlayer`.

```powershell
python -I movie.vpy test
python -I check.py
python -I test_player.py
```

The [graph test](../VFGPlayer/check.py) checks simulated graph indexing. The [player suite](../VFGPlayer/test_player.py) covers classification, escaping, the smoke gate and recovery. **Test and register** separately exercises the configured mpv with a 720p clip and requires proof of interpolation. It updates registration on success.

Measure raw GPU inference, including clone and synchronization, with these examples.

```powershell
python -I movie.vpy bench 1280 720 MEDIUM
python -I movie.vpy bench 1920 1080 MEDIUM RGB10A2
```

Record the GPU, driver, resolution, format, quality, mean and percentile times. Test sustained playback at the intended display refresh. Check seeking, pause, audio, subtitles and automatic step-down without saved preference changes. Verify fallback on an unsupported source.

## native-cuda

From `native-cuda` with the [build prerequisites](native-cuda.md) installed, use PowerShell 7.

```powershell
pwsh -NoProfile -File .\build.ps1
python -I test_player.py
```

The [integration suite](../native-cuda/test_player.py) checks libass and calls [test_engine.py](../native-cuda/test_engine.py) with 0 and 1 for both bit-depth paths. It generates temporary media with FFmpeg and opens small Vulkan windows. FFmpeg needs libx264, hevc_nvenc and hevc_metadata. Tests cover NV12 and P010, fractional targets, scaling, PQ metadata, software bypass and end of stream. Audio is discarded. Verify A/V sync, HDR appearance and subtitle behavior separately.

## ResolveOFX

Run `.\Build.cmd` from `ResolveOFX` with the [Resolve build dependencies](resolve.md) installed. The build runs [test_maxine_ofx.cpp](../ResolveOFX/test_maxine_ofx.cpp). To rerun with the bundled libraries in a new shell, use the following.

```powershell
$env:MAXINE_VFG_LIBS = (Resolve-Path '.\build\MaxineVFG.ofx.bundle\Contents\Win64\nvvfx_libs').Path
.\build\test_maxine_ofx.exe
```

Check for exit code zero. Coverage includes forward, reverse and shuffled clock mapping, cut handling, HDR extrema, alpha changes, signed row pitches, clipped copies, stream changes, resets and resource recreation. Standalone tests bypass Resolve host callbacks.

### Optional test inputs

| Switch | Input and expected behavior |
| --- | --- |
| `--trace-test` | Writes a synthetic diagnostic record. Isolate the process's LocalAppData if a real trace must stay clean |
| `--phase-stdin` | Integer OFX time and unsigned picture fingerprint pairs in render order. Suggests a fixed phase if adjacent changes uniquely identify one. This offline helper does not control rendering |
| `--cut-stdin` | Four contiguous 640 × 360 RGBA float32 frames in 0–1. Use distinct A0, A1, B0, B1 pictures with one cut between A1 and B0. Checks shuffled requests, two streams and both cut orientations |

This synthetic sequence should learn phase 1.

```powershell
@('24126 1','24127 1','24128 1','24129 2','24130 2','24131 3') |
    .\build\test_maxine_ofx.exe --phase-stdin
```

For a prepared raw cut sample, pass bytes through Python to avoid shell text conversion.

```powershell
python -c "import pathlib, subprocess; data=pathlib.Path('cut.rgba32f').read_bytes(); assert len(data)==4*640*360*4*4; subprocess.run(['build/test_maxine_ofx.exe','--cut-stdin'],input=data,check=True)"
```

### Verify inside Resolve

1. Use a moving 24 fps clip on a 60 fps timeline with Nearest conversion. Enable the effect and invalidate stale cache.
2. Test Follow Timeline with Auto and Manual 24. Inspect five-frame cycles in forward playback and reverse scrubbing. Confirm intermediate pictures are visible.
3. Trim the clip and compare automatic phase with the fixed phase calculated from the new run. Repeat at 120 fps, a fractional-rate pair and native-rate animation.
4. Check a hard cut and fast pan at sensitivity 0.550. Confirm the incoming shot appears on time with no flash back. Test Force Scene Cut and end the override.
5. Check alpha, HDR highlights, gradients, different resolutions and timeline jumps. Compare cached preview with an uncached export. Test the two manual modes separately.
6. Disable diagnostics. Record host version, GPU, driver, build revision, timeline and source rates, phase, quality, cache state, throughput and any failures.
