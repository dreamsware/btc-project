---
name: dp-export-buffer-starves-wilds
description: "The shared DP export buffer fills in generation order, so tames consume all 262144 slots and wilds get ZERO — collisions become arithmetically impossible"
metadata: 
  node_type: memory
  type: project
  originSessionId: 704d7f05-bab1-4a84-8291-89b185abf1f3
  modified: 2026-08-29T20:50:38.141Z
---

Found on the GPU box, 29/08/2026, once v11.11 made the DP export overflow visible:

```
[DP_OVERFLOW] GPU 0: 49896101 DPs generated, buffer holds 262144 — 49633957 dropped silently
[DP_GEN r1] generated: tame=262144 wild=0 total=262144 (expected tame=51417088 wild=102834176)
[FP_DIAG r1] cum_tame=261004 cum_wild=0 matches_total=0
```

**99.47% of DPs dropped, and wilds got exactly ZERO slots.**

The mechanism is worse than plain overflow: `d_dp_export` is a **single buffer shared by both
families**, filled in generation order via `atomicAdd`. Tames are generated first, so they consume
all 262144 slots before a single wild is ever written. With `wild = 0` a tame-wild collision is
**arithmetically impossible** — `matches_total = 0` is not a matching bug, it is the consequence.

**The fix is not just raising `DP_MODULUS` or `DP_EXPORT_CAPACITY`.** While the export is one shared
buffer, any temporal imbalance between the families can zero one of them out. Separate buffers per
family, or per-family quotas, make the failure *impossible* rather than *unlikely*.

This is the latent item from `READMEFIRST.md` §5 ("overflow dell'export DP… scartati in silenzio,
`d_dp_overflow_count` non collegato a niente") — it was not latent at all under the self-test
config, it was firing catastrophically. It compounds
[[selftest-48-does-not-exercise-dp-sizing]]: that config forces `DP_MODULUS=1024`, which is what
generates 50M DPs in one round.

With correct auto-sizing on a real target (dp≈42) DPs per round are tiny and the warning stays
silent — so this does not affect the 135/140-bit runs, only small-range configs with a forced small
`DP_MODULUS`. But the shared-buffer design flaw remains.

Credit: diagnosed by the agent on the GPU box. See [[lightspeed-v11-11-diagnostics-fixed]].

---

**FIXED in v11.12 (29/08/2026) — per-family quota.** Took the "per-family quotas" option above.
`dp_reserve_slot()` in `kangaroo_kernels.cu` caps each family at half the capacity before it can
take a slot; the counter is now `int[3]` (`[0]`=slot allocator, `[1]`=tame attempts, `[2]`=wild
attempts), zeroed every round. Chosen over two physical buffers because it leaves the buffer layout
and all five host drain sites **untouched** — same guarantee, smaller blast radius. No-op on a
correctly sized run (neither half is ever reached); only bites under overflow.

Verified on the 48-bit self-test:

```
[DP_GEN r1] generated: tame=131072 wild=24984 total=156056   (was: tame=262144 wild=0)
```

tames stop exactly at the 131072 quota, wilds now get slots → cross-type collisions possible again.
Correctness intact (ALL PASS, key db22d0e56040, HOST_VERIFY 0/20 mismatch), throughput unchanged
(0.910 GH/s — the gate is off the hot path). All 8 kernel export sites route through the helper.
