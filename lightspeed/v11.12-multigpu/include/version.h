#pragma once
#ifndef LIGHTSPEED_VERSION_H
#define LIGHTSPEED_VERSION_H

// ============================================================================
// LIGHTSPEED VERSION — SINGLE SOURCE OF TRUTH
//
//   >>> BUMP THIS ON EVERY UPDATE. <<<
//
// The version is printed at startup, stamped into success.txt, and shown in
// the launcher banner, so any log or result file can be traced back to the
// build that produced it. Without that, two runs whose logs disagree are
// impossible to tell apart.
//
// Convention: MAJOR.MINOR — bump MINOR for every change to the solver,
// MAJOR only for an architectural break.
// ============================================================================

#define LIGHTSPEED_VERSION        "11.12"
#define LIGHTSPEED_VERSION_MAJOR  11
#define LIGHTSPEED_VERSION_MINOR  12

// One line on what this version changed, shown at startup next to the number.
#define LIGHTSPEED_VERSION_NOTE \
    "DP export per-type quota: tame/wild can no longer starve each other in the shared buffer"

// ----------------------------------------------------------------------------
// CHANGELOG
//
// 11.12 - DP export buffer starvation fixed (dp-export-buffer-starves-wilds).
//         The export buffer is shared by tame and wild DPs via one counter;
//         whichever type emitted first could take all DP_EXPORT_CAPACITY slots,
//         leaving the other with ZERO. A cross-type collision needs both, so
//         the DP stream then produced no matches at all (self-test showed
//         tame=262144, wild=0, and the solve only survived via the
//         table-full intra-GPU fallback). Fix: dp_reserve_slot() caps each
//         type at half the capacity (counter is now int[3]: slot + 2 quotas).
//         No-op on a correctly sized run; only bites under overflow. Buffer
//         layout and host read path unchanged.
//
// 11.11 - Diagnostic fixes (no change to the solver math):
//       - HOST_VERIFY: reconstruct the point from the SIGNED 192-bit walk
//         distance (magnitude + point negation) instead of feeding the raw
//         limbs to secp256k1. Negative distances read as 0x...ffff... and were
//         producing spurious "X_lo MISMATCH!!" although the walk was correct.
//       - DP_GEN "expected" counts computed in 64-bit; num_tame*max_hops
//         overflowed int32 and printed a negative "expected wild".
//       - DP export overflow now warns ([DP_OVERFLOW]) with the dropped count
//         at every clamp site instead of dropping DPs silently past capacity.
//       - Hash-table audit no longer cries "[WARNING] Only WILD" when the
//         table is simply empty right after a refresh/clear.
//
// 11.10 - Throughput reporting rewritten to report honest GH/s. The old panel
//         invented an "EMH/s" unit (raw hop-rate x sqrt(6)), mislabelled the
//         hop-rate as "Collisions/s", and printed nonsense kernel_latency /
//         round_efficiency / warp_efficiency derived from broken formulas.
//         Now: Speed (round)/Speed (avg) in GH/s, plus % of the RTX 4090/5090
//         reference (14.5 / 19.3 GH/s). New [PERF] one-line summary for grep.
//         Measurement only — no change to the solver math.
//
// 11.9  - HashEntry: fingerprint moved off x.limbs[0] (which the DP mask
//         zeroes) to a 128-bit fingerprint from limbs[1..2].
//       - HashEntry: distance widened 128 -> 256 bit. On a 135-bit range ~97%
//         of tame distances exceed 2^128 and were being truncated, so every
//         genuine collision produced a wrong key. THIS was the blocking bug.
//       - Collisions: d_collision_found is now an atomic slot counter, not a
//         boolean. Previously only ONE collision per round was ever examined
//         and the rest were discarded unexamined — a real solution sitting
//         behind a degenerate one was silently thrown away.
//       - DP sizing: replaced the safety-factor-50 heuristic, which pushed
//         K_effective to ~56 against SOTA's 1.15 (~43x more work). Now sized
//         against both memory and overhead ratio, and the kangaroo count is
//         capped because the ratio scales linearly with it. K_effective 1.40.
//       - VRAM split 30/70 -> 60/40 in favour of the hash table.
//       - WILD+/WILD- mirror merges classified as USELESS (exact test:
//         d_wp + d_wm == 0 mod n) instead of being logged as false positives.
//       - GLV orbit recorded per collision; resolution predicts the correct
//         candidate instead of brute-forcing 12.
//       - Kangaroo id packed into the spare bits of is_wild; optional re-seed
//         of mirror-merged kangaroos (ENABLE_MIRROR_RESEED in main.cu).
//       - Startup hash-table self-test; aborts instead of burning GPU time.
//       - K_effective measured and reported on solve.
//       - Checkpoint format v2 (v1 files hold truncated distances, rejected).
//
// 11.8  - Multi-GPU baseline.
// ----------------------------------------------------------------------------

#endif // LIGHTSPEED_VERSION_H
