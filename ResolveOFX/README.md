# Maxine VFG OpenFX Plugin for DaVinci Resolve

[Documentation hub](../docs/README.md) · [Complete Inspector reference](../docs/resolve.md) · [Troubleshooting](../docs/diagnostics.md) · [Tests](../docs/testing.md)

Native C++17 + CUDA OpenFX (`OFX`) plugin wrapping NVIDIA Maxine `VideoFrameGeneration` (`RGB10A2` directly on GPU, no Python at render time or full-frame CPU transfers).

[Build and release history](BUILD_HISTORY.md) · [Changelog](CHANGELOG.md) · [Known issues](KNOWN_ISSUES.md)

## Features

- **Target Frame Rate** (`Follow Timeline` by default):
  - **Follow Timeline:** Renders via a stateless clock whose trim offset is automatically calibrated (`Cadence Timing = Auto`) from clean repeat transitions (`prevHeld && nextHeld`), staying immune to 60 fps Dynamic Zoom bursts and out-of-order caching. Manual `3:2 Phase` and `Cadence Offset` remain available as opt-in (`Cadence Timing = Manual`).
  - **Manual (Slow Motion):** Smooth AI slow motion using `Manual Target FPS` (e.g., `24` fps clip with `120` target = 5× slow motion on a 24 fps timeline).
  - **Manual (Custom Cadence):** Quantizes output to a custom intermediate cadence (`Manual Target FPS`).
- **Source Frame Rate:** `Auto (Clip FPS)` by default, or `Manual` override (automatically snaps `23.976`/`23.98` to exact `24000/1001` and `29.97` to `30000/1001`).
- **Quality:** `Low`, `Medium`, `High` (default).
- **Auto Scene Cut Detection & Controls:** Delegates scene cuts natively to Maxine's SDK by default (**Use Maxine Native Cut Detector = On**, avoiding heuristic false positives on fast motion and skipping double-run `ShotChange = 1` resets). Uncheck **Use Maxine Native Cut Detector** to opt in to the plugin's custom current-picture cut hold and **Scene Cut Sensitivity** (`0.550`), or keyframe **Force Scene Cut** on a specific frame.
- **HDR & wide-gamut CUDA pipeline:** Respects Resolve's `rowBytes` stride, preserves `< 0` and `> 1.0` HDR headroom when packing/unpacking `RGB10A2` on GPU, caches up to 3 `(width, height, quality)` TensorRT slots, and signals `ShotChange` across cuts and timeline jumps.

> **Playback tip:** `High` quality averages ~58 ms/frame at 1080p on an RTX 4070 SUPER (~17 fps uncached), whereas `Medium` averages ~8 ms/frame (~125 fps). Enable **Playback → Render Cache → Smart** in Resolve when previewing `High` on a 60 fps timeline, or preview in `Medium` and switch to `High` for final render.

## Build & Install

1. Run `Build.cmd` (requires Visual Studio 2022 Build Tools, CUDA Toolkit 12.x+, DaVinci Resolve OpenFX SDK at `C:\ProgramData\Blackmagic Design\DaVinci Resolve\Support\Developer\OpenFX`, and `nvidia-vfx` installed in Python so `nvvfx\libs\*.dll` can be bundled).
2. Run `Install.cmd` (copies `build\MaxineVFG.ofx.bundle` to `C:\Program Files\Common Files\OFX\Plugins\MaxineVFG.ofx.bundle`).
3. Restart DaVinci Resolve and apply **NVIDIA Maxine → Maxine VFG** on a timeline clip or Fusion node.

> **Tip for 24 → 60/120 fps timelines:** In Resolve, set the clip's **Retime Process** to **Nearest** so Resolve does not double-interpolate before passing source frames to Maxine VFG.

## Diagnostic Mode (1.12)

In Inspector → Effects → Open FX → Maxine VFG, turn on **Diagnostic Mode**, play or step through the affected region, then turn it off. The switch defaults to off. Only frames Resolve asks the plugin to render produce records. Cached playback can skip the plugin entirely.

Open `%LOCALAPPDATA%\MaxineVFG-trace.log`. Each line describes one render. The log rotates at 8 MiB and keeps one `.previous` file. It contains no images or media filenames. Diagnostic sampling and disk writes can slow playback.

- `t` is the OFX time. `mode` is 0 for Follow Timeline, 1 for Slow Motion and 2 for Custom Cadence.
- `probe` shows the requested time and comparison status. On CUDA the two numbers separated by `/` are sampled fingerprints of the current and requested images. `rgb` and `alpha` within a probe are peak absolute differences on a 64 × 36 grid. The full-image comparison decides equality. Matching fingerprints alone do not prove equality.
- In Follow Timeline, phase -1 uses the source clock. The clockAlpha value is the initial fraction. The outgoing field marks pre-cut retiming. At matching rates offset and next describe repeated drawings.
- The final `alpha` is the interpolation fraction. `pass=1` requests a copy. CUDA `result` distinguishes inference, cuts, identical pictures, window copies and errors. `cuda=0` indicates CPU processing.

In 1.12 Follow Timeline upsampling logs request order, render flags, scale, host temporal access, advertised retimer support, mapped and unmapped rates and ranges. An advertised context alone does not prove usable retiming. The active effect remains a filter or general effect. The left, right and output fields fingerprint the actual render buffers. After rendering, prev, minusHalf, current, plusHalf, next and next2 probe source times relative to the OFX request. These are sampled hashes, not absolute media frame IDs or presentation timestamps. Compare adjacent records at the same scale. Missing, unsupported and outside probes are explicit. Extra requests and GPU synchronization can slow playback. Turn diagnostics off for normal playback and delivery.

The existing --cut-stdin test also compares the custom guard with SDK automatic shot detection on isolated inference slots, reporting mean absolute RGBA errors against each endpoint. This comparison does not change the plugin's production detector.

## Frame rate and scene cuts (1.11)

Auto checks the unmapped source rate first and then the mapped clip rate. Some Resolve timelines expose only the timeline rate for both. At 47 fps or above, if neither property identifies a different source rate, the plugin uses **Manual / Auto Fallback FPS** when lower than the timeline rate. The default 24 fps is an assumption. For 23.976, 25, 30 or other footage set the original rate. For native high-rate media set the field to the timeline rate or bypass the effect. Manual always uses the value directly.

Follow Timeline upsampling uses the fractional part of OFX time times source FPS divided by timeline FPS plus **Cadence Offset**. The calculation is independent of previous requests. With **3:2 Phase** set to -1, set the source rate precisely and leave the offset at zero for aligned clips. For a trimmed clip, choose a fraction from 0 to 1 so the integer part advances when Resolve changes pictures. Fixed phases 0 to 4 instead repeat a five-tick cycle and ignore the offset. Fixed phases cannot track fractional drift. At matching rates the second exposure of a two-frame drawing is interpolated as before.

With Auto Scene Cut Detection enabled, the plugin looks up to two source pictures forward. At a hard cut it distributes the last same-shot interpolation across the final two exposures, fetching the previous picture on the last exposure. The final outgoing tick preserves the original picture. Missing neighbors or another hard cut can still require a hold.

Scene cuts use a 64 × 36 RGB grid with an 8-bin luma/chroma histogram and dark-scene energy floor. Flashes and subtle transitions can fool this heuristic. The GPU checks all RGBA pixels for identity separately. The full RGB range of both frames determines the shared 10-bit packing scale. Extreme highlights reduce precision elsewhere. Alpha is blended separately.

The GPU reads back a 12-byte result per cut probe. The extra lookahead increases temporal requests and grid comparisons. Maxine inference still serializes access to shared slots. Cuts, timeline jumps and instance switches can require an extra reset run. Partial CUDA render windows and incompatible bounds use a clipped copy with transparent black outside the source.

Build.cmd tests out-of-order hard-cut holds, interpolation with detection disabled, and switching host streams. For a real-cut regression, build/test_maxine_ofx.exe --cut-stdin accepts four sequential 640 x 360 RGBA float32 frames, normalized to 0..1, with a single cut between the second and third pictures. It checks shuffled renders on two streams, including both endpoint orientations in Auto and Manual. These tests simulate frame requests. Verify the rendered timeline in Resolve after installation.

Close Resolve before running Install.cmd. Reopen the project and invalidate any old cached output for the test clip. For the 24 fps test on a 60 fps timeline, use Follow Timeline, Auto and a fallback of 24. Check both Auto and Manual around the source cut. The first incoming picture should appear at frame 103 with no return to the outgoing shot.
