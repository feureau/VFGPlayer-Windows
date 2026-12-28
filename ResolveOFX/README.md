# Maxine VFG OpenFX Plugin for DaVinci Resolve

Native C++17 + CUDA OpenFX (`OFX`) plugin wrapping NVIDIA Maxine `VideoFrameGeneration` (`RGB10A2` directly on GPU, no Python at render time or full-frame CPU transfers).

## Features

- **Target Frame Rate** (`Follow Timeline` by default):
  - **Follow Timeline:** Automatically scans the local timeline neighborhood on GPU to detect the real repeat-run cadence (handling trimmed `3:2` pulldown clips, `120` fps timelines, and animation on 2s without phase mismatch).
  - **Manual (Slow Motion):** Smooth AI slow motion using `Manual Target FPS` (e.g., `24` fps clip with `120` target = 5× slow motion).
  - **Manual (Custom Cadence):** Quantizes output to a custom intermediate cadence (`Manual Target FPS`).
- **Source Frame Rate:** `Auto (Clip FPS)` by default, or `Manual` override.
- **Quality:** `Low`, `Medium`, `High` (default).
- **Auto Scene Cut Detection & Controls:** Avoids warping across hard cuts (preserving Resolve's current frame in Follow Timeline or holding the previous source frame in retiming modes), automatically passes through identical/static frames, and provides **Scene Cut Sensitivity** (for subtle or letterboxed cuts) plus a keyframeable **Force Scene Cut** override.
- **Zero-copy HDR & wide-gamut CUDA pipeline:** Respects Resolve's `rowBytes` stride, preserves `< 0` and `> 1.0` HDR headroom when packing/unpacking `RGB10A2` on GPU, caches up to 3 `(width, height, quality)` TensorRT slots, and signals `ShotChange` across cuts and timeline jumps.

> **Playback tip:** `High` quality averages ~58 ms/frame at 1080p on an RTX 4070 SUPER (~17 fps uncached), whereas `Medium` averages ~8 ms/frame (~125 fps). Enable **Playback → Render Cache → Smart** in Resolve when previewing `High` on a 60 fps timeline, or preview in `Medium` and switch to `High` for final render.

## Build & Install

1. Run `Build.cmd` (requires Visual Studio 2022 Build Tools, CUDA Toolkit 12.x+, DaVinci Resolve OpenFX SDK at `C:\ProgramData\Blackmagic Design\DaVinci Resolve\Support\Developer\OpenFX`, and `nvidia-vfx` installed in Python so `nvvfx\libs\*.dll` can be bundled).
2. Run `Install.cmd` (copies `build\MaxineVFG.ofx.bundle` to `C:\Program Files\Common Files\OFX\Plugins\MaxineVFG.ofx.bundle`).
3. Restart DaVinci Resolve and apply **NVIDIA Maxine → Maxine VFG** on a timeline clip or Fusion node.

> **Tip for 24 → 60/120 fps timelines:** In Resolve, set the clip's **Retime Process** to **Nearest** so Resolve does not double-interpolate before passing source frames to Maxine VFG.

## Frame rate and scene cuts (1.3)

Auto checks the unmapped source rate first and then the mapped clip rate. Some Resolve timelines expose only the timeline rate for both. At 47 fps or above, if neither property identifies a different source rate, the plugin uses **Manual / Auto Fallback FPS** when lower than the timeline rate. The default 24 fps is an assumption. For 23.976, 25, 30 or other footage set the original rate. For native high-rate media set the field to the timeline rate or bypass the effect. Manual always uses the value directly.

Follow Timeline requests Resolve's current picture first and uses one adjacent temporal sample for interpolation. Version 1.3 estimates the current source picture at the center of each timeline frame. This keeps the 60% interpolation step on the forward pair for 24 fps footage at 60 fps. At a detected hard cut it copies the picture at the current timeline timestamp, even if that is the second endpoint. The two retiming modes hold the outgoing picture until the next source sample.

With Auto Scene Cut Detection enabled, the plugin compares a 64 x 36 grid of RGB samples from the two requested source images. The decision depends only on the pair, including when scrubbing backwards. Only a four-byte decision is read back on the GPU path. Very fast motion, flashes or low-contrast cuts can fool the detector.

Resolve may switch CUDA streams between renders. Maxine stays bound to one stream for the lifetime of its loaded effect. A CUDA event orders input access and the plugin finishes writing the output before returning shared buffers to the next request.

Build.cmd tests out-of-order hard-cut holds, interpolation with detection disabled, and switching host streams. For a real-cut regression, build/test_maxine_ofx.exe --cut-stdin accepts four sequential 640 x 360 RGBA float32 frames, normalized to 0..1, with a single cut between the second and third pictures. It checks shuffled renders on two streams, including both endpoint orientations in Auto and Manual. These tests simulate frame requests. Verify the rendered timeline in Resolve after installation.

Close Resolve before running Install.cmd. Reopen the project and invalidate any old cached output for the test clip. For the 24 fps test on a 60 fps timeline, use Follow Timeline, Auto and a fallback of 24. Check both Auto and Manual around the source cut. The first incoming picture should appear at frame 103 with no return to the outgoing shot.
