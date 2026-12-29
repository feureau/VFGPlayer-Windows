# OFX build history

[Changes](CHANGELOG.md) Â· [Issues](KNOWN_ISSUES.md) Â· [Recovered hashes and evidence](historical-builds.json)

## Recovered releases

| Version | Source | Local evidence |
|---|---|---|
| 1.0 | 1373266 | Original plugin source |
| 1.1â€“1.2 | Unknown | Development notes only |
| 1.3 | 243b6c1 followed by 99fd3f8 | The tag selects the later revision declaring 1.3 |
| 1.4â€“1.5 | Unknown | No verified source or build records |
| 1.6 | 5cea02c | Last committed revision before the recovery |
| 1.7â€“1.11 | Unknown | Binary backups with verified copy hashes. No source tags |
| 1.12 | 866d94b | Installed-era binary and 279 version-marked trace entries. The release rebuild includes logging infrastructure |

The backfill date is the archive date. Original build times and toolchains are unknown. The initial console transcript ends after the frame-mapping test. It and legacy unversioned traces are under logs/unattributed. No missing output has been reconstructed. Individual local archives use logs/vVERSION/backfill. The raw archives are ignored by Git. Back them up separately.

## Verified release rebuild

On 2026-12-29 UTC, ofx-v1.12 at 3b7f625 passed the mapping, shuffled cut hold and Maxine GPU tests. The release folder is logs/v1.12/20261229T165501.883371Z. SHA-256 for the archived rebuild is 3d4705a2e7516600f6c191e685fdd1e399d9be28e8262673dc72a6adb340901d. MSVC 19.44.35229, CUDA 13.4.59 and 18 runtime DLL hashes were recorded. The initial manifest reported unknown for the Python distribution. Follow-up inspection found nvidia-vfx 0.2.1.0 and NVVideoEffects.dll file version 1.3.1.0.

The installed binary matched the backfill hash at verification time. The rebuilt DLL was not installed. The 279 version-matched records predate the rebuild and include 163 ordinary inferences, 46 inferences after reset and 70 passthroughs. They do not establish visual correctness of the rebuilt DLL. The release preflight rejected a dirty checkout as expected.

## Build and release

Run from ResolveOFX in a Windows command prompt with the normal CUDA, Visual Studio, Python and nvvfx prerequisites.

- **Build.cmd** builds and tests. Every run has a new UTC folder in logs/vVERSION. BuildCore.cmd is internal.
- **Build.cmd --capture** snapshots available Resolve diagnostics for the current source version without rebuilding. Run after a playback/export test and before log rotation. Records are matched by version and can include earlier runs. Check the installed hash separately.
- **Build.cmd --release** requires a clean Git checkout, a version bump in MaxineVFGPlugin.cpp and an unused ofx-vVERSION tag. Commit the source and updated release notes first. A passing build archives the plugin and creates a local annotated tag containing its SHA-256. Existing tags are never moved. Nothing is pushed.

Each build folder contains manifest.json, build.log, tests.log, diagnostics.log and observations.md. Successful builds also include MaxineVFG.ofx. The manifest records UTC times, Git state, input hashes, Python and nvvfx versions, compiler information, DLL hashes, result and binary hash. Failed builds cannot inherit a prior binary as their result. Preflight failures can occur before compiler logs open. A dirty snapshot identifies changed paths and hashes but cannot reconstruct uncommitted source.

Complete observations.md after testing real playback, seeking and export. Record failures as well as passes. Add a summary to this tracked history. An automated test pass alone leaves Resolve validation unverified.

## Rollback

Close Resolve. Check the archived plugin with Get-FileHash against its manifest. Preserve the current bundle. Restore the archived MaxineVFG.ofx into the bundle's Contents/Win64 directory only with compatible runtime DLLs. Otherwise rebuild the tagged source in a separate checkout with the matching toolchain and runtime. Run Install.cmd, reopen Resolve, invalidate affected cached output and verify the test clip. Historical binary-only archives lack complete runtime records.
