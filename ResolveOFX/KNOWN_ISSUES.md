# Known OFX issues

| Issue | Evidence | Workaround and verification |
|---|---|---|
| Trim-dependent cadence | The clock uses OFX time. Resolve can expose 60 for both rates on lower-rate footage. The v1.12 trace also reported an unmapped range of 0/0 | Use the original rate and verify the offset per trim. Compare an uncached sequential pass, seeks and an export |
| Historical snap-back | On 109 distinct adjacent comparisons from an earlier trace the 24 fps default clock predicted 22 backward steps. A 23.976 fps clock with offset 0.435 predicted none on that segment | This offset is specific to that trim. It is not a universal preset or proof of output quality |
| Cut behavior | Prior builds held the outgoing frame. The extended pair test produced five distinct outgoing ticks, but host image requests can still differ | Inspect both sides of cuts. Missing neighbors and consecutive cuts can require holds |
| Host access | The archived v1.12 sample advertised temporal access and did not advertise the retimer context | Inspect fractional probes and actual pair fingerprints. Hash equality is only a sampled comparison |
| Diagnostic overhead | Extra temporal reads, CUDA synchronization and disk writes can disturb playback | Turn off diagnostics for delivery and performance measurements |
| Render validation | Automated tests bypass Resolve callbacks. A trace alone cannot establish motion quality | Record the installed hash, timeline settings, cache state and actual output before closing an issue |

No continuous adaptive calibration or saved per-clip analysis is implemented in 1.12.
