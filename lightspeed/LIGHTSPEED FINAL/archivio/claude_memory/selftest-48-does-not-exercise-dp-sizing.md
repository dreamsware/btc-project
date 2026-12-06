---
name: selftest-48-does-not-exercise-dp-sizing
description: "config_selftest_48.txt hard-codes DP_MODULUS, so its K_effective reading is meaningless — do not read it as a regression"
metadata: 
  node_type: memory
  type: project
  originSessionId: 704d7f05-bab1-4a84-8291-89b185abf1f3
  modified: 2026-08-29T20:09:16.315Z
---

`config_selftest_48.txt` (the known-key 48-bit target, answer `db22d0e56040`) sets
**`DP_MODULUS=1024` and `HASH_CAPACITY=8388608` explicitly**. Explicit values bypass the new
auto-sizer entirely — that only runs when `DP_MODULUS=0`.

Consequence: the run reported

```
[DP_CHECK] fill=0.1%  overhead ratio=2353.688  ->  K_effective=2354.84
[K_MEASURE] K_effective = 13314.467
```

**This is not a regression and not a measurement of the sizing fix.** It is what forcing
`DP_MODULUS=1024` with ~19.3M kangaroos produces. The hash table also saturated to 100% and hit the
refresh/clear at the end of round 1, which is why the measured 13314 is ~5.6x worse than the 2354
the overhead formula predicted — the clear threw away accumulated work.

**The config was written to validate the collision→key chain, and it did that** (correct key,
first round, GLV prediction correct). It was never a throughput or sizing test.

To validate the sizing fix (target `K_effective ≈ 1.40`) a **separate config with
`DP_MODULUS=0`, `HASH_CAPACITY=0`, `TAME_SEEDS=0`, `WILD_KANGAROOS=0`** is needed, on a range large
enough that the auto-sizer has room — roughly 56–64 bits, so it still finishes in reasonable time.

See [[lightspeed-v11-9-build-verified]].
