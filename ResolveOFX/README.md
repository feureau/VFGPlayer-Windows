# Maxine VFG OpenFX Plugin for DaVinci Resolve

Native C++17 + CUDA OpenFX (`OFX`) plugin wrapping NVIDIA Maxine `VideoFrameGeneration` (`RGB10A2` directly on GPU, zero Python or CPU-copy overhead).

## Features

- **Target Frame Rate** (`Follow Timeline` by default):
  - **Follow Timeline:** Automatically matches the Resolve timeline frame rate (e.g., `24` / `23.976` fps clip on a `60` or `120` fps timeline).
  - **Manual (Slow Motion):** Smooth AI slow motion using `Manual Target FPS` (e.g., `24` fps clip with `120` target = 5× slow motion).
  - **Manual (Custom Cadence):** Quantizes output to a custom intermediate cadence (`Manual Target FPS`).
- **Source Frame Rate:** `Auto (Clip FPS)` by default, or `Manual` override.
- **Quality:** `Low`, `Medium` (default), `High`.
- **Auto Scene Cut Detection:** Avoids warping across hard cuts.
- **Zero-copy CUDA pipeline:** Converts Resolve's `RGBA32F` GPU buffer to `RGB10A2` on the host CUDA stream, runs `NvVFX_Run`, and unpacks back to `RGBA32F`.

## Build & Install

1. Run `Build.cmd` (requires Visual Studio 2022 Build Tools, CUDA Toolkit 12.x+, DaVinci Resolve OpenFX SDK at `C:\ProgramData\Blackmagic Design\DaVinci Resolve\Support\Developer\OpenFX`, and `nvidia-vfx` installed in Python so `nvvfx\libs\*.dll` can be bundled).
2. Run `Install.cmd` (copies `build\MaxineVFG.ofx.bundle` to `C:\Program Files\Common Files\OFX\Plugins\MaxineVFG.ofx.bundle`).
3. Restart DaVinci Resolve and apply **NVIDIA Maxine → Maxine VFG** on a timeline clip or Fusion node.

> **Tip for 24 → 60/120 fps timelines:** In Resolve, set the clip's **Retime Process** to **Nearest** so Resolve does not double-interpolate before passing source frames to Maxine VFG.
