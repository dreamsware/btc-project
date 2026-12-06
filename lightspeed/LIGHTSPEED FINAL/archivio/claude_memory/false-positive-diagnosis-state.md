---
name: false-positive-diagnosis-state
description: "What is proven, disproven and still open about Lightspeed's false positives — so it is not re-derived from scratch"
metadata: 
  node_type: memory
  type: project
  originSessionId: 704d7f05-bab1-4a84-8291-89b185abf1f3
  modified: 2026-08-29T20:10:03.225Z
---

State of the false-positive investigation as of 29/08/2026, v11.9. Full write-up lives in
`READMEFIRST.md` in the project folder.

**PROVEN FATAL — distance truncated to 128 bit.** `HashEntry` kept only `dist_lo`/`dist_hi`. On a
135-bit range `half_range ≈ 2^133` and `stride ≈ 2^112.6`, so ~97% of tame distances exceeded
2^128. Worse, `dist192_to_mod_n()` reduces mod n, so a negative distance is stored as `n − |d|`,
just under 2^256 — all four limbs are required. Effect: a genuine collision produced a wrong key,
`verify_solution_kernel` correctly rejected it, the code logged `[GLV] FALSE POSITIVE`, reset and
carried on — **finding the solution, mangling it, discarding it**. Fixed.

**PROVEN — only one collision per round was examined.** `atomicCAS(collision_found, 0, 1)` let a
single collision write `solution`; every other one incremented `collision_count` and was discarded
unread. A real solution sitting behind a degenerate one was thrown away. Fixed with an atomic slot
counter and 64 records.

**DISPROVEN — the fingerprint entropy collapse was NOT causing false positives.** The DP test and
the fingerprint both used `x.limbs[0]`, leaving ~18 bits of real entropy, and I initially claimed
this made spurious collisions certain by pigeonhole. **Simulation refuted it:** the bucket hash
mixes `limbs[2]` and `limbs[3]`, so equal-fingerprint entries land in far-apart buckets and are
never compared within the 64-slot probe window. Measured 0 false positives over 200k DPs even at
85% fill. The 128-bit fingerprint fix was kept as hardening (and because it makes GLV sound), not
as the cure. Do not re-assert the pigeonhole claim.

**OPEN — WILD+/WILD- mirror merges.** Under the negation map wild- is wild+ with a negated offset:
one mirrored family. A merge with `d_wp + d_wm == 0 (mod n)` carries exactly zero information, and
once merged the pair walks identically forever, re-reporting at every DP. Now detected, counted as
`[USELESS]` and skipped. **Whether this accounts for the observed volume is still unconfirmed** —
it needs the `[COLL_CNT]` line from a real run.

**VERIFIED ON HARDWARE 29/08/2026.** v11.9 built and ran on the GPU box: all three `[HT_SELFTEST]`
checks PASS, and the 48-bit known-key target returned exactly `db22d0e56040` on round 1. The
distance-truncation fix is confirmed — the collision→key chain works. The mirror-merge question is
still open: that run was a single round, far too short to produce any.

See [[lightspeed-v11-9-build-verified]], [[lightspeed-version-branches]] and
[[bump-version-every-update]].
