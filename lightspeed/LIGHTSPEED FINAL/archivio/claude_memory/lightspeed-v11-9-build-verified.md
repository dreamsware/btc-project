---
name: lightspeed-v11-9-build-verified
description: v11.9 compiles and solves a known-key target on real hardware — the collision-to-key chain is fixed and verified
metadata: 
  node_type: memory
  type: project
  originSessionId: 704d7f05-bab1-4a84-8291-89b185abf1f3
  modified: 2026-08-29T20:08:38.254Z
---

**29/08/2026 — v11.9 built and run on the GPU box (`dreamsware-btc8A`, RTX 3080, 68 SM). It works.**

- `[HT_SELFTEST] result: ALL PASS` — all three checks (cross-type collision, 256-bit distance
  round-trip, fingerprint entropy) pass on real hardware.
- The 48-bit known-key target solved and returned **exactly `db22d0e56040`**, round 1.
  **The collision→key chain is repaired**: the 128-bit-distance truncation was the blocking bug and
  it is gone.
- The GLV orbit tag works as designed: `[GLV] metadata prediction: CORRECT — deterministic
  (tried 1 candidate)`. 12 brute-forced candidates reduced to 1 predicted. The fallback can be
  dropped when this is seen consistently.
- No mirror merges, no false positives in that run — it was one round, far too short to expose them.

**One compile error, mine:** `kernels/kangaroo_kernels.cu:2738`, `kang_id` undefined inside
`handle_dp_event_noinline`. Packing `kang_id` into `packed_wild` was applied there too, but that
function did not have it in scope. It is `__device__ __noinline__` and **currently never called**
(dead code). Fixed by adding `int kang_id` to its signature.

**Build-environment quirks on that box (not solver bugs):**
- `libsecp256k1.a` lives in `/usr/lib/x86_64-linux-gnu/`, not `/usr/local/lib/`. Both the
  `Makefile` and the `lightspeed.sh` dependency check had to accept that path.
- Remaining warnings are benign: `#1650-D` on unused `secp256k1_ec_pubkey_negate` return values.

Auth on that box is a **Claude Max account** (no `ANTHROPIC_API_KEY` in env), unlike the Windows
machine which uses an API key.

See [[lightspeed-throughput-baseline]] and [[selftest-48-does-not-exercise-dp-sizing]].
