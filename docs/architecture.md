# Architecture and source map

[Documentation](README.md) · [Tests](testing.md)

All three implementations use NVIDIA Maxine Video Frame Generation. They differ in who owns decoding, frame timing, memory and recovery. A fix to one path does not automatically change the others.

## Windows player

```text
Explorer → VFGPlayer.exe → pythonw.exe -I player.py play
  → PyAV eligibility check
  → mpv with VapourSynth → movie.vpy → CUDA conversion and Maxine
  → mpv without the filter if ineligible or after recovery
  ↔ ipc.py monitors playback through a Windows named pipe
```

- [Launcher.cs](../VFGPlayer/Launcher.cs) is the WinForms entry point. [Setup.cmd](../VFGPlayer/Setup.cmd) builds it using the .NET Framework compiler. [Register.cmd](../VFGPlayer/Register.cmd) and [Remove.cmd](../VFGPlayer/Remove.cmd) expose the per-user integration commands.
- [player.py](../VFGPlayer/player.py) owns configuration, classification, smoke testing and mpv invocation. Its checks include sampled presentation timestamps, pixel format, dimensions, field order and color metadata. The timestamp tolerance is 2 ms. Sampling can miss a format change elsewhere in a movie.
- [movie.vpy](../VFGPlayer/movie.vpy) constructs the VapourSynth graph. A persistent engine avoids repeating expensive initialization across seeks. The GPU converts YUV and RGB, scales large inputs and interpolates in RGB8 or RGB10A2. Duration metadata preserves playback time. mpv handles presentation, audio and subtitles.
- [ipc.py](../VFGPlayer/ipc.py) connects to a per-process Windows pipe, monitors the proof of a generated frame, reports OSD status, and tracks dropped frames. Its default startup budget is 45 seconds. After repeated timeouts or sustained drops the launcher can restart at the last known position.

The launcher passes media and conversion settings to the filter through the child environment. `VFG_SOURCE`, `VFG_MODE` and `VFG_TARGET` identify the source and processing settings. `VFG_ENCODING`, `VFG_MATRIX`, `VFG_RANGE`, `VFG_TRANSFER` and `VFG_PRIMARIES` describe color handling. `VFG_MAX_WIDTH` and `VFG_MAX_HEIGHT` constrain processing dimensions. `VFG_PROOF` and `VFG_LOG` support startup verification and diagnostics. Use the settings UI for everyday configuration.

## Native CUDA player

```text
VFGNative.exe → private mpv → NVDEC CUDA surfaces
  → vfg_cuda filter → cached endpoint conversion → Maxine
  → hardware frame pool → Vulkan presentation
```

| Layer | Responsibility |
| --- | --- |
| [Launcher.cs](../native-cuda/Launcher.cs) | Selects the movie, reads preferences and constructs the private runtime environment |
| [build.ps1](../native-cuda/build.ps1), [packages.py](../native-cuda/packages.py), [ucrt64.sha256](../native-cuda/ucrt64.sha256) | Fetch and verify build inputs, stage dependencies and record machine-local paths |
| [configure.py](../native-cuda/configure.py), [cuda.cmd](../native-cuda/cuda.cmd) | Integrate the filter into mpv and compile the CUDA DLL |
| [vf_vfg_cuda.c](../native-cuda/vf_vfg_cuda.c) | Validate surfaces, track output timestamps, keep adjacent frames, compute phase, bypass invalid inputs and handle end of stream |
| [vfg.h](../native-cuda/vfg.h), [vfg.cu](../native-cuda/vfg.cu) | Define the C interface, manage the CUDA context and Maxine effect, convert NV12 or P010 to packed RGB and back |

The scheduler computes each target timestamp from an origin and an integer tick. Between adjacent source timestamps A and B, interpolation uses `(target − A) / (B − A)`. Seeking clears cached state. The production filter keeps video surfaces on the GPU. The integration test separately reads samples back for verification.

## Resolve OpenFX

```text
Resolve → getFramesNeeded → render → validate images and row pitches
  → Follow Timeline or manual frame mapping
  → current picture copy, CPU blend, or CUDA interpolation
  → full-range pack → Maxine → unpack RGB and blend alpha
```

- [MaxineVFGPlugin.cpp](../ResolveOFX/MaxineVFGPlugin.cpp) and [factory header](../ResolveOFX/MaxineVFGPlugin.h) define controls, declare temporal requests and fetch images. The effect expects float RGBA. Different bounds and partial CUDA render windows use a clipped copy with transparent black beyond the input.
- [FrameMapping.h](../ResolveOFX/FrameMapping.h) contains source-rate selection, manual mapping, anchored pairs and 3:2 phase learning. See the [five-frame example](diagnostics.md). The phase tracker belongs to an effect instance.
- [SceneCut.h](../ResolveOFX/SceneCut.h) holds the shared sensitivity default and 64 × 36 detection grid. Cut detection combines changed-pixel ratio, mean difference and relative or absolute energy. Bright flashes and fast camera moves can resemble cuts.
- [CudaKernel.cu](../ResolveOFX/CudaKernel.cu) respects signed byte strides. It separates sampled cut scoring from full-image RGBA equality and RGB range reduction. A common range preserves negative and above-white data within 10-bit precision. Extreme outliers can reduce precision elsewhere. The GPU unpacks RGB and blends alpha separately.
- [MaxineEngine.cpp](../ResolveOFX/MaxineEngine.cpp) and [engine header](../ResolveOFX/MaxineEngine.h) load the runtime, manage CUDA resources and cache up to three effects by width, height and quality using least-recently-used eviction. The bundled `nvvfx_libs` directory takes priority over `MAXINE_VFG_LIBS` and Python installation discovery.
- Each loaded effect keeps an inference stream. Events order input access from the host stream. Shared inference slots serialize execution. Cadence comparisons have separate synchronization. After a discontinuity the engine can discard a reset run before generating the requested image. On a hard cut, Follow Timeline holds the current host image. Manual modes hold the outgoing endpoint.
- [RenderTrace.h](../ResolveOFX/RenderTrace.h) appends one record per diagnostic render and rotates the local trace. [Build.cmd](../ResolveOFX/Build.cmd) and [Install.cmd](../ResolveOFX/Install.cmd) handle packaging and deployment.

## Design history

The [original proposal](../VFG-Player-Design.docx) prioritized local double-click playback, 1080p60 Medium, 8-bit SDR and 24 or 24000/1001 fps. The implemented player also accepts additional constant rates and supported HDR formats, scales large sources and monitors playback. The native mpv build and Resolve plugin are independent implementations. The repository supplies source-based setup scripts. Treat a signed installer and proposed qualification goals in the design document as planning material.

The Resolve 1.4 work addressed image bounds, HDR range, engine reuse and cut resets. Version 1.5 added opt-in traces. Version 1.6 changed Follow Timeline and introduced a fixed or learned 3:2 phase. The current source defaults Scene Cut Sensitivity to 0.550.
