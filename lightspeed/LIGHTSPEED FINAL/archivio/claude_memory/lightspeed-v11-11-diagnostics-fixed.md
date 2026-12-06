---
name: lightspeed-v11-11-diagnostics-fixed
description: "v11.11 fixed four diagnostic-only bugs and made throughput reporting honest (GH/s) — solver math unchanged, selftest still ALL PASS"
metadata:
  node_type: memory
  type: project
  originSessionId: 95ab486c-cbcc-4676-96e9-015382422e51
  modified: 2026-08-29T22:45:00.000Z
---

**29/08/2026 — v11.10 + v11.11 on the GPU box (RTX 3080). Measurement/diagnostics only; the solver
math is untouched and the 48-bit selftest still returns `db22d0e56040`, `[HT_SELFTEST] ALL PASS`.**

**v11.10 — honest throughput.** The perf panel invented an `EMH/s` unit (raw hop-rate × √6),
mislabelled the hop-rate as `Collisions/s`, and printed nonsense `kernel_latency` /
`round_efficiency` / `warp_efficiency` from broken formulas. Rewritten (`src/info_performance.cpp`
+ the `[R%d]` line in `main.cu`) to report **`Speed (round)` / `Speed (avg)` in GH/s** plus
**`vs RTX 4090` %**, and a new grep-able `[PERF] throughput=… GH/s` line. Confirmed: `0.897 GH/s`,
6.2 % of a 4090 — consistent with [[lightspeed-throughput-baseline]].

**v11.11 — four diagnostic bugs (all diagnostic-only; none affected solves):**

- **HOST_VERIFY sign bug (the real one).** `[HOST_VERIFY]` rebuilt the point by feeding the raw
  `k.distance` limbs to secp256k1. But the *walk* keeps distance as a SIGNED 192-bit value in
  `limbs[0..2]` (`limbs[3]` unused) — it is only reduced mod n at DP events (`dist192_to_mod_n`).
  So a negative distance reads as `0x…ffff…` and produced spurious `X_lo MISMATCH!!` even though
  the walk was correct. Fix: take the 192-bit magnitude, build `|d|·G`, negate the point if the
  distance was negative. Result: **0 mismatches / 20 OK** (was ~7/20); the negative-distance
  kangaroos now verify.
- **DP_GEN int32 overflow.** `num_tame * max_hops` (e.g. 6.4M×8192 = 52.6e9) overflowed int32, so
  `expected wild` printed **negative** (`-2023424`). Now computed in 64-bit → `expected
  tame=51417088 wild=102834176`.
- **DP export overflow silent drop → now `[DP_OVERFLOW]`.** The export buffer clamps at
  `DP_EXPORT_CAPACITY = 262144`; DPs past that were dropped without a word. All clamp sites in
  `main.cu` now warn with the dropped count. This is the §5 latent item made visible.
- **AUDIT false alarm.** When the hash table is empty right after a refresh/clear the audit cried
  `[WARNING] Only WILD in hash table`. Now the both-zero case prints `table empty (just
  refreshed/cleared)` instead.

**What `[DP_OVERFLOW]` immediately revealed on the 48-bit selftest:** `49896101 DPs generated,
buffer holds 262144 — 49633957 dropped` (**99.5 %**). That is *why* the DP-stream collision path
never engaged and the solve fell back to the table-full intra-GPU path — a large part of why the
selftest K is meaningless (see [[selftest-48-does-not-exercise-dp-sizing]]). On the real target
with proper sizing (dp≈42) DPs/round are tiny and this warning stays silent — correct behaviour.

Version bumped 11.9 → 11.10 → 11.11 with changelog in the same edits ([[bump-version-every-update]]).
See [[lightspeed-v11-9-build-verified]].
