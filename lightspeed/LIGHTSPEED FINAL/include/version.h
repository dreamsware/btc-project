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

#define LIGHTSPEED_VERSION        "11.26"
#define LIGHTSPEED_VERSION_MAJOR  11
#define LIGHTSPEED_VERSION_MINOR  26

// One line on what this version changed, shown at startup next to the number.
#define LIGHTSPEED_VERSION_NOTE \
    "Client/server mode merged into the solver; folder is relocatable"

// ----------------------------------------------------------------------------
// CHANGELOG
//
// 11.26 - ONE definitive tree: the 11.25 solver plus the client/server mode that
//         only existed in the old 12.8 branch (which lacked every fix since 11.8).
//         Solver math and kernels are UNTOUCHED; standalone runs behave as in
//         11.25 (48-bit self-test still returns db22d0e56040).
//
//       - Server (./lightspeed-server, plain g++): holds the DP table, detects
//         tame/wild collisions on the 128-bit fingerprint, resolves the key on
//         the CPU with the same 12-candidate GLV logic as the solver, verifies
//         k*G against the public key, and tells every client to stop.
//       - Client: SERVER_ADDRESS=host:port in the config. Range, public key,
//         DP modulus, jump table (same seed on every client!) and MAX_HOPS come
//         from the server. DPs are streamed as the solver's own 56-byte
//         DPExportEntry (no kernel change). Each client shifts its seed lattice
//         by client_id/1024 of a stride so no two clients start on one point.
//       - A client that resolves locally reports the key; the server verifies it
//         before broadcasting. Solver versions must match (handshake rejects).
//       - Constraint: the export buffer holds 262144 DPs per GPU per round, so
//         choose DP_MODULUS >= (kangaroos * MAX_HOPS) / 100000 or DPs are lost.
//       - Portability: launchers and Makefile use no absolute paths; nvcc and
//         libsecp256k1 are auto-detected; a moved/copied folder no longer forces
//         a rebuild, and a failed rebuild never deletes the working binary.
//
// 11.25 - The herd cap had no upper bound, and sqrt(N)/700 stops binding as the
//         range grows: at 69 bits it allows 24.5M, so the herd stayed at
//         whatever VRAM gave (8.25M). The herd is now
//         clamp(sqrt(N)/700, 1,000,000, 2,228,224).
//
//       - HONEST STATUS OF THE EVIDENCE: the upper bound is kept on PRINCIPLE,
//         not because we measured it. An unbounded herd is clearly wrong as the
//         range grows, and RCKangaroo allocates 2,228,224 kangaroos regardless
//         of range — our number matches theirs. But our own measurement did NOT
//         confirm a gain, and the first version of this entry claimed it did.
//
//         What happened: a 3-arm factor isolation on puzzle #70 (4 runs each,
//         randomized) gave auto 257.0 s / herd-capped 148.8 s / herd+DP 129.6 s,
//         suggesting 1.73x from the herd alone. The confirmation runs of the
//         shipped v11.25 on the same puzzle then gave 771.0, 1176.7 and 465.7 s,
//         and re-running the EXACT arm-B config with the v11.25 binary exceeded
//         600 s. Not a regression: v11.25 on puzzle #60 medians 31.8 s against
//         v11.24's ~34 s, same config both sides.
//
//         Pooling every run of the identical configuration on #70
//         (herd 2.23M, DP 2^22, hash 2^24):
//             128.6  137.0  160.7  169.6  465.7  771.0  1176.7
//             n=7, median 169.6 s, spread 9.2x
//
//         A 9.2x spread on an identical configuration swamps the 1.73x the
//         factor isolation appeared to show. The first four runs happened to be
//         the tight ones; the next three were the tail.
//
//       - So: keep the cap, do not quote a speedup for it. To resolve an effect
//         of this size on a 69-bit range you need on the order of 15-20 runs per
//         arm, not 4 — hours per arm. On puzzle #60 the same lesson appeared as
//         a flat 3x3x3 grid: spread between cells 2.68x against noise inside one
//         cell of up to 2.97x.
//
//       - Rule of thumb this campaign paid for: randomize or interleave the
//         order, repeat, compare medians, prefer K over wall time, and before
//         announcing any gain ask whether it clears the noise.
//
// 11.24 - The hash table auto-sized from VRAM is itself a slowdown, and
//         DP_TARGET_COUNT needed one more octave. Puzzle #60, three runs each:
//
//             67M-entry table, DP 2^16 (v11.23 default)   74.4-81.7 s
//             16.7M-entry table, DP 2^16                  35.9-47.6 s
//             16.7M-entry table, DP 2^17                  15.4-19.0 s
//
//         A 3584 MB table thrashes L2 and memory for nothing: at solve it sits
//         at 0.1% fill either way. HASH_CAPACITY auto-sizing is now capped at
//         16,777,216 entries (896 MB) and the freed VRAM goes to kangaroos.
//         DP_TARGET_COUNT 5,000 -> 2,500 so the sizer lands on 2^17 for #60.
//       - Running total against the v11.20 default on puzzle #60:
//         223.5 s -> ~17 s. Same key recovered every time.
//
// 11.23 - DP_TARGET_COUNT 20,000 -> 5,000. The count is computed with
//         K_SOTA = 1.15 while measured K on these ranges is 8-16, so the sizer
//         was delivering ~7x the DPs it asked for and landing one to three
//         octaves below the optimum. On #60 it picked 2^14 and ran in 88-97 s
//         against 16.5 s at 2^17. At 5,000 it picks 2^17 for #60 and ~2^22 for
//         #70, and still produces ~35k real DPs — above the 16.5k where K was
//         seen to degrade.
//
// 11.22 - Herd cap restored, on a measured basis this time. 11.21 made the old
//         cap advisory because its overhead-ratio model is disproven; that was
//         right about the model and wrong about the effect. Without any cap the
//         VRAM auto-detect gives 8.25M kangaroos on puzzle #60 and K goes to
//         28.9. Sweep at a fixed DP of 2^17, one run per point:
//
//             kangaroos     time     K_eff    GH/s
//               557,040    83.7 s    77.02    1.280   <- too few, K explodes
//             1,114,080    16.5 s     9.48    0.770   <- optimum
//             2,228,208    26.4 s    18.75    0.750
//             4,456,416    26.5 s    16.98    0.727
//             8,249,424    41.2 s    29.65    0.704   <- VRAM auto-detect
//
//         New rule: kangaroos <= sqrt(N)/700, floored at 1,000,000. Both ends
//         of the sweep hurt and the middle is flat, so this is a plateau, not a
//         knife edge. On a 140-bit target sqrt(N)/700 is ~1.2e18 and the cap
//         never binds — the card still sets the herd, as before.
//       - Caveat, stated because it matters: K is noisy run to run. The same
//         config (2.23M at 2^17) measured K=7.63 in the DP sweep and K=18.75
//         here. Single runs locate a plateau, they do not resolve its floor.
//
// 11.21 - DP auto-sizing was picking the worst end of the range. Measured on
//         puzzle #60 end to end: 223.5 s with the auto-sizer, 15.3 s at the
//         right DP. 14.6x, no code path changed, same key found both times.
//       - The chain: HASH_CAPACITY is auto-sized from spare VRAM (67,108,864
//         entries, 3584 MB), then calculate_optimal_dp_modulus picked the
//         SMALLEST DP that would fill that table to 40%. A big table forces a
//         tiny DP: it chose DP_MODULUS = 32 for #60. A DP every 32 hops means
//         a hash insert plus two GLV lookups every 32 hops, and that path
//         costs ~5.3x a hop, so throughput collapsed from 1.44 to 0.174 GH/s.
//         At the measured optimum the table sits at 0.07% fill either way —
//         the 3.5 GB it was trying to use was never the constraint.
//       - Sweep behind the change (fixed herd 2,228,208, one run per point):
//
//             DP      #60 time  #60 K   #60 GH/s  |  #70 time  #70 K
//             2^5       69.5 s  13.84    0.170    |
//             2^8       28.9 s   7.29    0.259    |
//             2^11      30.4 s   8.04    0.268    |
//             2^14      26.3 s   8.73    0.352    |  1170.7 s  15.87
//             2^17      15.3 s   7.63    0.748    |   450.0 s  14.81
//             2^20      17.9 s  22.84    1.674    |   371.5 s  16.32
//
//       - New policy: DP as LARGE as possible subject to still producing
//         DP_TARGET_COUNT = 20,000 distinguished points. The table constraint
//         survives as a LOWER bound only (a larger DP makes fewer DPs, so it
//         always fits).
//       - The kangaroo cap is now advisory. It rested on
//         `overhead = num_kangaroos * DP / sqrt(N)`, which does not describe
//         this machine: it predicts K rising from 1.9 to 386 between DP=2^8
//         and DP=2^17 on #60, and measured K over that span is flat at 7-9.
//         Enforcing it at the new DP would cut the herd to ~6k kangaroos and
//         starve the GPU. The ratio is still printed, labelled as unenforced.
//       - Not fixed here: HASH_CAPACITY is still auto-sized from VRAM and is
//         ~99.5% wasted at solve. Freeing it is a separate change.
//
// 11.20 - Jump calibration. The jump table was under-sized by exactly one bit,
//         and that — not the negation map — was what was destroying K.
//       - `step_base = (half_range_bits + 1) / 2` now gets a permanent +1.
//         Measured with a paired design (BLOCCO G, 3 Sep 2026): 30 random 47-bit
//         keys x 5 calibrations x 2 arms (negation map ON/OFF), same keys in the
//         same time windows, 274 of 300 runs completed. Median K:
//
//             delta    ON      OFF
//              -2    26.20    3.16
//              -1     6.89    2.16
//               0     3.20    1.77   <- the calibration up to 11.19
//              +1     1.73    1.72   <- optimum, the two arms tie
//              +2     1.88    1.94
//
//         At +1 the symmetric arm goes from K=3.20 to 1.73 — better on 24 of the
//         30 keys — and the two arms tie. Time gain 1.85x on the median, 1.53x
//         on the mean. Data in CAMPAGNA_7/dati/blocco_G.csv.
//       - The starting hypothesis was backwards: it was assumed the arm WITHOUT
//         symmetry had jumps that were too small. The opposite is true — that arm
//         is nearly insensitive to calibration (1.77 -> 1.72), while the one with
//         symmetry varies 15x across the range tested.
//       - This does NOT close point #7. At the right calibration the symmetry
//         merely ties; it still does not pay the sqrt(2) it should. The three
//         defects diagnosed on 31 Aug (dead kernel, jmp2 that is a copy of jmp1,
//         kprev_arr patch breaking path merging) are untouched.
//       - LS_STEP_DELTA is kept, but is now an ABSOLUTE override rather than
//         additive: LS_STEP_DELTA=0 reproduces the pre-11.20 calibration exactly,
//         so the delta values keep the meaning they have in the Blocco G CSV.
//         Needed to finish the campaign (delta +2 has 13 keys missing, +3 untested).
//       - Solver math otherwise untouched: one integer, one line.
//
// 11.19 - Two leftovers of the same class of error, both measurement-only;
//         the solver math is untouched.
//       - The hash-table audit ran AFTER the refresh that empties the table at
//         85% fill (refresh at main.cu:1719, audit was at 2104). Every time the
//         refresh fired, the audit found an empty table and printed "nothing to
//         audit this round" — in exactly the rounds where it was needed. Same
//         root cause as 11.18: reading a state after clearing it. This is also
//         why `Hash fill: 0.00%` and `entries=0` showed up while a collision
//         was being found. The audit is now captured BEFORE the refresh, same
//         cost, same cadence (rounds % 5 == 0 || rounds == 1).
//       - The panel was still reporting the NOMINAL hop count that 11.18 had
//         just abolished, in two places:
//           src/info_performance.cpp — speed_hist recomputed as
//             kangaroos * max_hops * rounds, ignoring the already-corrected
//             total_hops it is handed. Panel said "Speed (avg): 4.357 GH/s"
//             while [R1] said 1.515 GH/s: same round, 2.9x apart.
//           main.cu — the per-GPU "Hops this round" field, left at
//             kangaroos * max_hops: 157,953,294,336 shown against 5.030e10
//             measured.
//         The DP attempt counter is now kept per GPU as well, so the per-GPU
//         panel has a measured figure of its own instead of the all-GPU sum.
//         Acceptance test: the [R] line and the panel must print the SAME
//         number. Before this version they could not.
//
// 11.18 - Hop count made honest. Measurement only; solver math untouched.
//         Until now: hops_this_round = kangaroos * max_hops, an ASSUMPTION the
//         host never checked. Blocks that exit early on
//         `if (*d_collision_found) goto writeback_rc;` never walk, yet were
//         counted in full. On the 48-bit self-test the tame kangaroos hold the
//         low indices, so their blocks are scheduled first and complete; the
//         moment the first wild block starts, the tame table is already full,
//         the collision fires and EVERY later wild block exits at step 0.
//         Measured inflation: 3.10x — and it propagated silently into GH/s,
//         into K_effective and into every "years for #135" estimate.
//         The DP attempt counters read since v11.15 are a step meter: a DP
//         occurs on average every DP_MODULUS hops, so
//         hops ~= dp_attempts * DP_MODULUS, with ~1/sqrt(n) relative error.
//         Corrected figures on the same self-test:
//           throughput  0.882 GH/s -> 0.283 GH/s   (DP_MODULUS=1024)
//           throughput  4.691 GH/s -> 1.492 GH/s   (DP_MODULUS=2^20)
//           K_effective 13314      -> 4291
//         The estimate is used only when plausible (positive, not above the
//         nominal); otherwise the nominal is used and labelled an upper bound.
//         New [HOPS] line states how many kangaroos did not walk.
//       - Note for the record: v11.16's "the wild kangaroos do not walk" was
//         WRONG and is retracted. It was this same early exit. The proof is
//         that tame DPs sit at 95.5% of a FULL round's expectation, so the
//         round was not truncated for them.
//
// 11.16 - [DIAG_WALK], host-side only; no kernel change, no solver change.
//         v11.15 revealed that wild kangaroos generate 42,923 DPs against
//         102,834,176 expected (2,395x short) while tame hit 96.5% of theirs.
//         A cross-type collision needs both, so this is the strongest
//         candidate for the astronomic K_effective.
//         The obvious probe — per-type hop counters inside the kernel — was
//         rejected: kernelA_rcstyle16 sits at 126 registers and the ceiling for
//         2 blocks/SM is 128. Two more registers would halve occupancy and
//         corrupt the very measurement being taken.
//         Instead: a kangaroo's distance is updated ONLY when it hops, so if it
//         is unchanged after a round that kangaroo did not walk. Round 1 on
//         GPU 0 snapshots 8 windows x 256 kangaroos per type before and after
//         the kernel and reports how many walked, plus the average and maximum
//         distance advanced and any type mismatch against the expected layout
//         (tame in [0,num_tame), wild after). Cost: ~590 KB of transfers, once.
//
// 11.15 - [DP_OVERFLOW] was unreachable code; diagnostics only, solver math
//         untouched. d_dp_export_count is an int[3] — [0] slots granted,
//         [1] tame DPs attempted, [2] wild attempted — but all five host read
//         sites copied only [0]. [0] cannot exceed capacity by construction
//         (dp_reserve_slot returns -1 before incrementing past it), so
//         `if (dp_count > DP_EXPORT_CAPACITY)` was dead at every site and the
//         warning added in 11.11 has never once fired — not even on the 48-bit
//         self-test, where 99.9% of the DPs are dropped. The v11.12 per-type
//         quota made the truncation silent again by capping [0] even earlier.
//         [1] and [2] held the real figure and were memset to 0 unread each
//         round. New read_dp_export_counts() reads all three, reports the
//         per-type drop with the percentage lost, and flags an int32 wrap of
//         the attempt counters.
//       - [DP_GEN] said "generated" while counting what was in the buffer,
//         i.e. the clamped figure — hence the suspicious "tame=131072",
//         exactly half of DP_EXPORT_CAPACITY. It now prints generated (device
//         counters) AND exported (buffer contents) side by side.
//
// 11.14 - OOM fix; no change to the solver math. main.cu allocated
//         sizeof(Kangaroo) * kangaroos of PINNED (non-swappable) host memory
//         "for info display / tests" and re-transferred the whole array from
//         device to host EVERY round. On the 48-bit self-test that is
//         144 B x 19,281,408 = 2.59 GiB held for the life of the run; the
//         process reached 5.4 GiB RSS on a box with 7.7 GiB of RAM.
//         Result on 30/08/2026 at 19:06: the kernel OOM-killer killed
//         lightspeed_core, systemd-journald then missed its 3-minute watchdog
//         and was SIGABRT'd, its user journal was corrupted, the VS Code snap
//         scope lost a process and the graphical session restarted. The crash
//         popup blamed journald, which was the victim, not the cause.
//         Only TWO elements were ever read on the host — kangaroo 0 (first
//         tame) and kangaroo num_tame (first wild) — by test_drift() and
//         print_info_range(). Both now take a 2-element probe buffer filled by
//         copy_kangaroo_probe(): 288 B instead of 2.59 GiB, and the per-round
//         2.59 GiB device-to-host transfer is gone with it (it was a large
//         part of the ~5.2 s "verify+audit" per round).
//         test_drift() now takes the two kangaroos by reference;
//         test_tame_stride() and test_wild_range(), which scan the full array
//         and are commented out, carry a warning that they must copy their own
//         range if ever re-enabled.
//
// 11.13 - Instrumentation only; the solver math is untouched and the 48-bit
//         self-test still returns db22d0e56040 with [HT_SELFTEST] ALL PASS.
//         Three measurements were reporting things that were not true:
//       - compute_sm_occupancy() always queried launch_kangaroo_mega_kernel,
//         which with K>=8 is NEVER launched and carries SHARED:0. The kernel
//         that actually runs is a kernelA_rcstyle<K> with ~40 KB of static
//         shared, and it is that shared — not the registers — that caps it at
//         2 blocks/SM. It now queries the kernel the dispatcher selects for
//         this K, and prints which of the three limits (registers / shared /
//         threads) is the binding one.
//       - [REGS-LINKED] listed walk_batch<8/16/24> but not rcstyle12/16/24/32,
//         so the live kernel's register count was never printed at all. The
//         "156 regs" everyone was quoting belongs to walk_batch<16>, which is
//         never launched. rcstyle16 is 126. Census extended.
//       - The perf panel read NVML AFTER the round, with no kernel resident,
//         and presented that as the load figure: 135 W on a 3080 whose solver
//         actually draws 268 W avg / 339 W peak, with memory at 83% and SW
//         Thermal Slowdown active (clock 1935 -> 1425 MHz of a 2115 max).
//         Power, clock, temperature and memory utilisation are now sampled by
//         a background thread DURING the round; the panel shows avg/max and a
//         throttling flag. If no in-kernel sample exists the old instantaneous
//         reading is shown, labelled "(idle!)".
//         Consequence: the card is NOT half-idle with occupancy headroom, it is
//         saturated and heat-limited. Fix the thermals before the kernels.
//       - Reverted [EXPERIMENT #3], an uncompiled edit dated 29/08 23:20 that
//         set __launch_bounds__(256,3) on kernelA_rcstyle16. It does not link:
//         with -rdc=true an 80-register cap cannot call glv_hash_table_lookup
//         (100) or industrial_hash_table_insert (92), so `make` failed with
//         nvlink error 255. It could not have helped either — 3 x 40960 B of
//         shared exceeds the 100 KB/SM budget, so 3 blocks/SM is unreachable
//         whatever the register count.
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
