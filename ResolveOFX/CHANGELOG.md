# Maxine VFG changes

This reconstruction uses the Git revisions in [Build history](BUILD_HISTORY.md), surviving binaries and development notes. A recorded change does not establish that the issue was resolved in Resolve.

| Version | Change and reason | Evidence or limitation |
|---|---|---|
| 1.0 | Initial CUDA OpenFX wrapper and frame mapping | Source snapshot |
| 1.1 | Early timing work | Mentioned in development notes. Exact changes and tests unavailable |
| 1.2 | Source-rate fallback and current-picture hold to prevent cut flicker | Notes report backward motion in 39 of 40 five-frame groups in a 60 fps export |
| 1.3 | Adjusted left/right pair selection for the middle of a repeat cycle | Two source revisions. Model tests covered a specific trimmed 24 fps sample |
| 1.4 | No independently identifiable revision | Unknown |
| 1.5 | No independently identifiable revision | Unknown |
| 1.6 | Current-picture phase learning, manual phase and GPU diagnostics | Source snapshot. Learning could depend on request order |
| 1.7 | Broader rate handling, phase recovery and separate matching-rate exposure checks | Binary and notes. Changing fingerprints prevented stable detection |
| 1.8 | Tolerant RGB comparison replaced exact fingerprint comparison for cadence | Binary and notes. A fixed threshold lost phase on moving footage |
| 1.9 | Compared relative changes across five timing positions | Binary and notes. Initial passthrough caused holds while learning |
| 1.10 | Provisional origin and earlier response to extra exposures | Binary and notes. Seeking could produce a different initial phase |
| 1.11 | Timestamp-based clock, manual offset and extended outgoing interpolation | Binary and notes. Trim alignment still matters |
| 1.12 | Added host capabilities, render flags, input/output fingerprints and fractional probes. Compared SDK and custom cut handling in the existing test harness | Source and binary. Kept the custom cut guard because the SDK selected the incoming picture at 75% in one hard-cut sample |
| 1.13 | Added `HybridClockCalibrator` (auto-calibrating double-precision circular arc from clean `prevHeld && nextHeld` transitions, immune to 60 fps zoom bursts and out-of-order renders), NTSC rate snapping (`23.976` → `24000/1001`), defaulted `Use Maxine Native Cut Detector` to `On` (eliminating heuristic false-cut triggers and double-run `ShotChange = 1` resets by default, with custom cut hold opt-in), made manual `Cadence Timing` opt-in, and removed `OutgoingAlpha` (`t + 2` pre-cut lookahead bounce) | Source, binary (`logs/v1.13`) and `--replay-trace` against 2,338 captured `v1.12` Resolve renders (`0 / 1,629` consecutive-step mismatches vs `544` in `v1.12`). Verify live playback and export in Resolve |

## Maintaining this file

For each release describe the symptom, reason for the change, implementation, test coverage and residual risk. Link the entry to the source tag and validation notes. Keep local media paths and raw logs out of Git.
