# Maxine VFG 1.6 for DaVinci Resolve

[Documentation](README.md) · [Diagnostic Mode](diagnostics.md) · [Tests](testing.md) · [Source](../ResolveOFX/)

## Build, install and update

Use Windows x64 with an NVIDIA GPU supported by the installed Maxine runtime and a compatible driver. Build from `ResolveOFX\`. Python locates the DLLs during packaging. Resolve runs the compiled C++17 and CUDA plugin.

| Dependency | What the script expects |
| --- | --- |
| Visual Studio 2022 Build Tools | C++ workload, Windows SDK and `VC\Auxiliary\Build\vcvars64.bat` under the VS 2022 BuildTools installation |
| CUDA Toolkit | 12.x or later with `nvcc`, headers and x64 libraries. The script checks PATH, then CUDA 13.4 and 12.8 locations. |
| Resolve OpenFX SDK | `C:\ProgramData\Blackmagic Design\DaVinci Resolve\Support\Developer\OpenFX` with OpenFX 1.4 headers and Support sources |
| Python and NVIDIA VFX | `import nvvfx` must work. The installed package needs the VideoFrameGeneration runtime in `nvvfx\libs`. See the dependency commands in [player setup](../VFGPlayer/Setup.cmd). |

```powershell
python -c "import nvvfx, pathlib; print(pathlib.Path(nvvfx.__file__).parent / 'libs')"
.\Build.cmd
```

[Build.cmd](../ResolveOFX/Build.cmd) compiles the CUDA kernels and OpenFX support library, links the plugin, copies the runtime DLLs and runs the standalone GPU tests. Wait for **Build succeeded**. An existing bundle on disk alone does not prove the tests passed.

1. Save your work and close Resolve. Keep a copy of the installed bundle if rollback matters.
2. Run `.\Install.cmd` from `ResolveOFX\` and accept the administrator prompt. [Install.cmd](../ResolveOFX/Install.cmd) replaces the entire existing `C:\Program Files\Common Files\OFX\Plugins\MaxineVFG.ofx.bundle` with `build\MaxineVFG.ofx.bundle`. Files kept inside the old bundle will be removed.
3. Reopen Resolve. On the Edit page apply **Effects → Open FX → NVIDIA Maxine → Maxine VFG** to the clip. Open **Inspector → Effects → Open FX**. The plugin can also be applied in Fusion where the host supports the required temporal inputs.
4. Clear stale cached output for the test clip when comparing builds. Existing instances can retain saved controls. Verify sensitivity and phase explicitly.

To remove the effect, close Resolve and move only the MaxineVFG bundle out of the OFX Plugins directory. To roll back, restore the complete previous bundle including its matching DLLs. Reopen Resolve and check projects that reference the effect.

## Inspector reference

| Control | Default | Behavior |
| --- | --- | --- |
| Target Frame Rate | Follow Timeline | Normal-speed interpolation at the host timeline rate |
| Manual Target FPS | 60 | 1–240. Active for the two manual modes |
| Source Frame Rate | Auto (Clip FPS) | Reads unmapped then mapped clip rates. Manual uses the field below |
| Manual / Auto Fallback FPS | 24 | 1–240. When Auto sees only the timeline rate, a lower fallback is used on timelines at 47 fps or higher |
| Quality | High | Low, Medium or High. Try Medium for preview |
| Auto Scene Cut Detection | On | Enables scene cut handling (uses Maxine's native SDK detector by default) |
| Use Maxine Native Cut Detector | On | Delegates cut detection directly to Maxine's SDK (no heuristic false positives or double-run `ShotChange = 1` resets). Uncheck to opt in to the plugin's custom cut hold |
| Scene Cut Sensitivity | **0.550** | 0–1 in 0.05 increments (enabled when Use Maxine Native Cut Detector is unchecked). Raise for missed cuts, lower if motion triggers false cuts |
| Force Scene Cut | Off | Keyframe a hold across a specific transition. Turn it back off after the transition |
| Cadence Timing | Auto (Calibrated Clock) | Auto calibrates the stateless clock from clean repeat transitions (ignoring 60 fps zoom bursts). Manual enables 3:2 Phase and Cadence Offset |
| 3:2 Phase | −1 | Active in Manual Cadence Timing. Values 0–4 fix a repeating 3:2 pattern |
| Cadence Offset | 0 | Active in Manual Cadence Timing. Fraction of a source frame added to the source clock |
| Diagnostic Mode | Off | Writes render decisions to a [local log](diagnostics.md). Disable after testing |

Resolve may also show its own controls such as Use Alpha. Saved project settings can differ from the defaults above.

## Choose a timing mode

**Follow Timeline** keeps normal speed. Set the timeline to the intended delivery rate. Use Nearest for source rate conversion to avoid feeding pre-interpolated pictures to the effect. If Retime and Scaling is disabled, check the active project and timeline defaults. A stored Optical Flow selection alone does not establish that it is active.

**Manual (Slow Motion)** advances through source time at source FPS divided by Manual Target FPS per output frame. At 24 source FPS and 120 target FPS, each source interval takes five output frames. That gives 5× slow motion on a 24 fps timeline or 2× on a 60 fps timeline. The effect does not extend the edit or retime audio.

**Manual (Custom Cadence)** rounds the timeline time down to an intermediate target tick before mapping to source pictures. A 48 fps target on a 60 fps timeline repeats some output positions. This is also useful as a diagnostic comparison with Follow Timeline.

## Practical starting points

| Material | Timeline | Source setting | 3:2 Phase |
| --- | --- | --- | --- |
| 24 fps live action or animation | 60 | Manual 24 if Auto is ambiguous | −1 for playback, fixed after diagnosis |
| 24000/1001 fps | 60000/1001 | Use the exact reported rate when available | Automatic when the ratio is 2.5 |
| 24 fps | 120 | 24 | Ignored for this integer ratio |
| 25 or 30 fps | 60 | Enter the actual source rate if metadata is conformed | Ignored |
| Native 60 fps | 60 | Manual 60 or bypass to preserve every picture | Ignored |

For mixed animation on ones, twos and threes, use the **encoded source rate**. A 24 fps file can contain 12 distinct drawings per second while its camera and background continue moving at 24. Setting 12 globally changes the timing model for every element. At matching rates the effect can interpolate the second exposure of an exact two-frame hold. Longer holds, motion inside repeated drawings and compression changes can defeat that heuristic.

At 1080p the [original plugin notes](../ResolveOFX/README.md) report roughly 58 ms per High inference and 8 ms per Medium inference on an RTX 4070 SUPER. A 60 fps display allows 16.7 ms per output frame, including decoding and other effects. Use Medium for preview or enable Playback → Render Cache → Smart. Verify the final render at the intended quality.
