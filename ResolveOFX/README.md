# Maxine VFG OpenFX Plugin for DaVinci Resolve

[Documentation hub](../docs/README.md) · [Complete Inspector reference](../docs/resolve.md) · [Troubleshooting](../docs/diagnostics.md) · [Tests](../docs/testing.md)

Native C++17 + CUDA OpenFX (`OFX`) plugin wrapping NVIDIA Maxine `VideoFrameGeneration` (`RGB10A2` directly on GPU, no Python at render time or full-frame CPU transfers).

## Features

- **Target Frame Rate** (`Follow Timeline` by default):
  - **Follow Timeline:** Uses the OFX timestamp and the adjacent source picture for frame-rate conversion.
  - **Manual (Slow Motion):** Smooth AI slow motion using `Manual Target FPS` (e.g., `24` fps clip with `120` target = 5× slow motion on a 24 fps timeline).
  - **Manual (Custom Cadence):** Quantizes output to a custom intermediate cadence (`Manual Target FPS`).
- **Source Frame Rate:** `Auto (Clip FPS)` by default, or `Manual` override.
- **Quality:** `Low`, `Medium`, `High` (default).
- **Auto Scene Cut Detection & Controls:** Avoids warping across hard cuts (preserving Resolve's current frame in Follow Timeline or holding the previous source frame in retiming modes), automatically passes through identical/static frames, and provides **Scene Cut Sensitivity** (default 0.550, adjustable for subtle or letterboxed cuts) plus a keyframeable **Force Scene Cut** override.
- **HDR & wide-gamut CUDA pipeline:** Respects Resolve's `rowBytes` stride, preserves `< 0` and `> 1.0` HDR headroom when packing/unpacking `RGB10A2` on GPU, caches up to 3 `(width, height, quality)` TensorRT slots, and signals `ShotChange` across cuts and timeline jumps.

> **Playback tip:** `High` quality averages ~58 ms/frame at 1080p on an RTX 4070 SUPER (~17 fps uncached), whereas `Medium` averages ~8 ms/frame (~125 fps). Enable **Playback → Render Cache → Smart** in Resolve when previewing `High` on a 60 fps timeline, or preview in `Medium` and switch to `High` for final render.

## Build & Install

1. Run `Build.cmd` (requires Visual Studio 2022 Build Tools, CUDA Toolkit 12.x+, DaVinci Resolve OpenFX SDK at `C:\ProgramData\Blackmagic Design\DaVinci Resolve\Support\Developer\OpenFX`, and `nvidia-vfx` installed in Python so `nvvfx\libs\*.dll` can be bundled).
2. Run `Install.cmd` (copies `build\MaxineVFG.ofx.bundle` to `C:\Program Files\Common Files\OFX\Plugins\MaxineVFG.ofx.bundle`).
3. Restart DaVinci Resolve and apply **NVIDIA Maxine → Maxine VFG** on a timeline clip or Fusion node.

> **Tip for 24 → 60/120 fps timelines:** In Resolve, set the clip's **Retime Process** to **Nearest** so Resolve does not double-interpolate before passing source frames to Maxine VFG.

## Diagnostic Mode (1.6)

In Inspector → Effects → Open FX → Maxine VFG, turn on **Diagnostic Mode**, play or step through the affected region, then turn it off. The switch defaults to off. Only frames Resolve asks the plugin to render produce records. Cached playback can skip the plugin entirely.

Open `%LOCALAPPDATA%\MaxineVFG-trace.log`. Each line describes one render. The log rotates at 8 MiB and keeps one `.previous` file. It contains no images or media filenames. Diagnostic sampling and disk writes can slow playback.

- `t` is the OFX time. `mode` is 0 for Follow Timeline, 1 for Slow Motion and 2 for Custom Cadence.
- `probe` shows the requested time and comparison status. On CUDA the two numbers separated by `/` are sampled fingerprints of the current and requested images. `rgb` and `alpha` within a probe are peak absolute differences on a 64 × 36 grid. The full-image comparison decides equality. Matching fingerprints alone do not prove equality.
- For 3:2 conversion, `sample` identifies the current picture while learning. `phase=-1` means learning, and `step` gives the position in the five-frame cycle. `map` gives the requested pair. When rates match, `offset` and `next` describe repeated drawings.
- The final `alpha` is the interpolation fraction. `pass=1` requests a copy. CUDA `result` distinguishes inference, cuts, identical pictures, window copies and errors. `cuda=0` indicates CPU processing.

## Frame rate and scene cuts (1.6)

Auto checks the unmapped source rate first and then the mapped clip rate. Some Resolve timelines expose only the timeline rate for both. At 47 fps or above, if neither property identifies a different source rate, the plugin uses **Manual / Auto Fallback FPS** when lower than the timeline rate. The default 24 fps is an assumption. For 23.976, 25, 30 or other footage set the original rate. For native high-rate media set the field to the timeline rate or bypass the effect. Manual always uses the value directly.

Follow Timeline uses the current picture as an anchor. Resolve can return adjacent original source pictures for temporal requests, even when repeated pictures appear on the output timeline. At 24 → 60 or 23.976 → 59.94 fps, interpolation advances 0%, 40%, 80%, 20%, 60% across a 3:2 cycle. Other conversions use timestamp-based pairs. At matching rates the plugin checks for two-frame exposures and blends the second toward the next drawing. Identical source pairs hold.

**3:2 Phase** defaults to −1 (automatic). During sequential playback the plugin compares current-picture samples across renders until it observes enough changes to identify the rhythm, then locks it for that instance. Before lock it uses the clip range start. Still images, repeated drawings, noise, or nonsequential renders can delay or confuse detection. For consistent timing from the very first frame, set a fixed value from 0 to 4 before rendering. Use the OFX time of the first frame of a three-frame hold modulo 5. For example, a run starting at 24126 gives 1. Use the actual media rate, even for animation drawn on twos.

Scene cuts use a 64 × 36 RGB grid. Flashes and subtle transitions can fool this heuristic. The GPU checks all RGBA pixels for identity separately. The full RGB range of both frames determines the shared 10-bit packing scale. Extreme highlights reduce precision elsewhere. Alpha is blended separately.

The GPU reads back 20 bytes per 3:2 learning sample and a 12-byte result before interpolation. Cadence probes can overlap inference. Maxine inference still serializes access to shared slots. Cuts, timeline jumps and instance switches can require an extra reset run. Partial CUDA render windows and incompatible bounds use a clipped copy with transparent black outside the source.

Build.cmd tests out-of-order hard-cut holds, interpolation with detection disabled, and switching host streams. For a real-cut regression, build/test_maxine_ofx.exe --cut-stdin accepts four sequential 640 x 360 RGBA float32 frames, normalized to 0..1, with a single cut between the second and third pictures. It checks shuffled renders on two streams, including both endpoint orientations in Auto and Manual. These tests simulate frame requests. Verify the rendered timeline in Resolve after installation.

Close Resolve before running Install.cmd. Reopen the project and invalidate any old cached output for the test clip. For the 24 fps test on a 60 fps timeline, use Follow Timeline, Auto and a fallback of 24. Check both Auto and Manual around the source cut. The first incoming picture should appear at frame 103 with no return to the outgoing shot.
