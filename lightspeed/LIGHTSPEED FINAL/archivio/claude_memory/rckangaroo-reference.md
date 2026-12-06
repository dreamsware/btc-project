---
name: rckangaroo-reference
description: "RCKangaroo — the reference ECDLP solver to benchmark Lightspeed against, with its published parameters"
metadata: 
  node_type: memory
  type: reference
  originSessionId: 704d7f05-bab1-4a84-8291-89b185abf1f3
  modified: 2026-08-29T15:52:31.265Z
---

**Repo:** https://github.com/RetiredC/RCKangaroo (GPLv3, language reported as Assembly).
Author profile https://github.com/RetiredC hosts 4 repos: RCKangaroo, Kang-1, Kang-2, RCAsm.
Releases: https://github.com/RetiredC/RCKangaroo/releases

Published parameters, useful as the benchmark Lightspeed is measured against:

- Method **SOTA v2** (kangaroo with symmetry), **K = 1.15** — ~1.8× fewer operations than the
  classic K = 2.10. Author's variants: Classic 2.10, 3-way 1.60, Mirror 1.30, SOTA 1.15, SOTA+ ~1.0.
- **DP bits accepted: 14–32.** Range supported: 32–170 bits.
- Throughput claimed: **14.5 GH/s on RTX 4090, 19.3 GH/s on RTX 5090** with the "turbo kernels".
- v4.0 (28 July 2026) introduced turbo kernels in pure assembly via RCAsm, with a "triple
  Montgomery trick" reducing inverse computation to ~3% of GPU resources, kept out of the main loop.
- CLI: `-gpu`, `-pubkey`, `-start`, `-range`, `-dp`, `-max`, `-tames`. Result written to
  `RESULTS.TXT`.

Notable: v4.0 shipped the **same day** the #135 prize was swept — see
[[puzzle-135-solved-retarget-needed]].

Reported de relato (Habr, «по его словам», not primary-verified): puzzle #130 took ~400 RTX 4090
for 2 months. #135 is 2^2.5 ≈ 5.66× that work, so ~377 GPU-years — which is why the
"5 months on 200 GPUs" figure only reconciles with precomputed tames. See
[[lightspeed-remaining-work]].
