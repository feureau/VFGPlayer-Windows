# VFGPlayer for Windows

Choose the workflow that matches where you want to see generated frames. Each component builds independently. Installing a player does not install the Resolve effect.

| Goal | Guide | Entry point |
| --- | --- | --- |
| Double-click local MKV or MP4 files, use Explorer integration and automatic recovery | [VFG Player](player.md) | [Setup.cmd](../VFGPlayer/Setup.cmd) |
| Play through a private mpv build with NVDEC and CUDA | [Native CUDA](native-cuda.md) | [build.ps1](../native-cuda/build.ps1) |
| Interpolate a clip in DaVinci Resolve or render slow motion | [Maxine VFG 1.6](resolve.md) | [Build.cmd](../ResolveOFX/Build.cmd) then [Install.cmd](../ResolveOFX/Install.cmd) |
| Diagnose repeated frames, animation holds or cuts | [Resolve diagnostics and trace example](diagnostics.md) | Inspector → Effects → Open FX → Diagnostic Mode |
| Change or validate the implementation | [Architecture and source map](architecture.md) · [Tests and release checks](testing.md) | Run only the suite for the component you changed |

## First run

For movie playback start at 60 fps and Medium. Check the display refresh rate and dropped frames before moving to 120. Both players leave the source file untouched. For editing, set the Resolve timeline to the delivery rate and start with Follow Timeline. The effect cannot add display slots beyond the timeline rate.

| Capability | VFG Player | Native CUDA | Resolve OFX |
| --- | --- | --- | --- |
| Host | mpv + VapourSynth | Private mpv + Vulkan | Resolve |
| Python during playback or render | Yes | No | No |
| Quality choices | Low, Medium, High | Low, Medium, High | Low, Medium, High |
| Output timing | 60 or 120, including NTSC variants | 60 or 120 profiles | Timeline or manual timing |
| Default processing size | Fit within 1920 × 1080 | Fit within 1920 × 1080 | Host image bounds |
| Recovery | Step down or reopen at source rate | Filter bypass | Copy or CPU blend, depending on render path |
| Settings | Per-user JSON | Reads player target and quality, accepts flags | Per-effect Inspector controls |

## Repository and distribution

- [Repository overview](../README.md) and [original engineering proposal](../VFG-Player-Design.docx). The proposal records the initial scope. See [implementation differences](architecture.md) before relying on its assumptions.
- [Player source ZIP](../VFGPlayer-Windows.zip) contains the ten original player files. Use the checkout for this documentation, native CUDA and Resolve. The archive is a snapshot and can differ from the working tree.
- [Repository license](../LICENSE) contains GNU GPL v3. Third-party runtimes, SDK files and media are separate. Review their distribution terms before sharing built packages.

Commands in the guides use Windows PowerShell or PowerShell 7 as indicated. Start each section in the directory it names. Generated executables and runtime directories are local build outputs.
