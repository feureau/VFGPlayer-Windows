# Diagnosing repeated frames in Resolve

[Documentation](README.md) · [Installation and controls](resolve.md) · [Regression tests](testing.md)

## Record a useful trace

1. Check that the effect is enabled, the source rate matches the encoded media, and the timeline has enough output frames. Choose a moving section with a visible cut.
2. In Inspector → Effects → Open FX → Maxine VFG, turn on **Diagnostic Mode**. Invalidate old render cache for the clip if needed.
3. Play forward for several seconds. Repeatedly rendering one paused timestamp gives no cadence evidence. Step backward separately to check scrubbing.
4. Turn off diagnostics and inspect the newest records. Logging adds sampling and disk overhead. It captures no frame images or media names.

```powershell
$log = Join-Path $env:LOCALAPPDATA 'MaxineVFG-trace.log'
Get-Item -LiteralPath $log | Select-Object Length, LastWriteTime
Get-Content -LiteralPath $log -Tail 20
Get-Content -LiteralPath $log | ForEach-Object {
    if ($_ -match '\bresult=([^ ]+)') { $Matches[1] }
} | Group-Object | Sort-Object Count -Descending
```

The file appends across runs and rotates at 8 MiB to `MaxineVFG-trace.log.previous`. Check modification time and isolate the relevant render sequence before interpreting totals. Only frames requested from the effect produce records. A cached result or a skipped effect can leave the file unchanged.

## Read a record

| Fields | Interpretation |
| --- | --- |
| `instance`, `t` | Effect instance and OFX time. A trim can place OFX time far from the timeline timecode |
| `mode`, `cuda` | 0 Follow Timeline, 1 Slow Motion, 2 Custom Cadence. CUDA 1 selects GPU processing. CPU processing uses copies or linear blends |
| `fps`, `mapped`, `period` | Output FPS, host mapped FPS and timeline/source ratio in Follow Timeline. A mapped value of 60 can coexist with 24 fps source media |
| `sample`, `valid` | Current-picture fingerprint during 3:2 learning and whether sampling succeeded |
| `phase`, `step` | −1 while learning, otherwise the fixed or learned origin. Step is the position within five output frames |
| `map`, `hold` | Pair times and the timestamp to copy on a mapped hold. When passing through, the pair may be unused |
| `probe`, `offset`, `next` | Temporal comparison, observed repeat offset and neighboring image availability in the repeat path. Version 1.5 also logged `run`, `span` and `search` for converted footage |
| `rgb`, `alpha` inside a probe | Maximum sampled differences on a 64 × 36 grid. A matching fingerprint cannot prove full-frame identity |
| Final `alpha`, `pass` | Fraction between source pictures and the requested copy flag. Zero alpha is normal at a source anchor |
| `autoCut`, `forceCut`, `quality` | Scene cut options and quality index 0 Low, 1 Medium, 2 High |
| `result`, `error` | CUDA outcome and any reported inference error. Early exits or CPU renders can lack a CUDA result |

## Interpret common outcomes

| Observation | What to check |
| --- | --- |
| `inference` or `inference-after-reset` | Maxine ran. A cut, timeline jump or effect instance switch can require a reset. Check the actual output and playback speed separately |
| Every frame says `passthrough` | Compare rates, alpha and mode. Check for v1.5 repeat scanning. Confirm the installed build and clear stale cache |
| `identical` or `same-buffer` | Both inputs represent a hold or share storage. Test a visibly moving section |
| `scene-cut` during fast motion | Lower sensitivity from 0.550 or briefly disable Auto Scene Cut Detection for comparison |
| Missed cut or warping | Raise sensitivity, then keyframe Force Scene Cut if needed. Verify both sides of the cut |
| `window-copy` | The render window or image bounds differ. Test at full frame and check crop, sizing and upstream effects |
| `fallback` or `cuda-probe-error` | Read the error, verify the runtime DLLs and run the standalone GPU test. Check Resolve's GPU processing mode |
| `phase=-1` persists | Play a moving section sequentially. For random access or holds, set a fixed phase using the method below |
| Effect present but no log | Confirm Diagnostic Mode, the installed bundle, fresh rendering and write access to LocalAppData. Check `%APPDATA%\Blackmagic Design\DaVinci Resolve\Support\logs\ResolveDebug.txt` for plugin loading |

## Why 24 → 60 failed in version 1.5

The original diagnostic session recorded 418 passthrough decisions with CUDA enabled. Every request reported `offset=0 run=1`. The current picture repeated across timeline renders, but the temporal probes returned adjacent source pictures. The scanner assumed that requesting a neighboring time returned the neighboring conformed timeline output. It therefore saw no repeat and skipped inference. Custom Cadence produced distinct frames in the same test, isolating the failure to Follow Timeline.

The five-frame example below uses letters for sampled images.

| OFX time | Previous probe | Current | Next probe | v1.6 phase-1 interpolation |
| --- | --- | --- | --- | --- |
| 24126 | A | B | C | B at 0% |
| 24127 | A | B | C | B → C at 40% |
| 24128 | A | B | C | B → C at 80% |
| 24129 | B | C | D | C → D at 20% |
| 24130 | B | C | D | C → D at 60% |

Version 1.11 uses a deterministic source clock. Compare clockAlpha at the same OFX time after a seek. The outgoing field marks the final pair before a cut. For fractional ratios check the source rate and Cadence Offset.

Version 1.6 learns from the **current picture across consecutive renders**. It uses the clip range start provisionally and locks when at least two picture transitions leave one possible phase. Automatic detection can be ambiguous during long holds, noise, seeks or out-of-order rendering. For reproducible exports, take the OFX start time of a three-picture run modulo five. Here `24126 % 5 = 1`. Enter **1** in 3:2 Phase for this example. Other trims can need different values.

A replay of 45 captured samples learned phase 1 on sample five and scheduled 36 interpolations. These are scheduling decisions. The replay does not measure GPU throughput or verify rendered image quality. Recheck the installed version on the timeline before relying on it for delivery.
