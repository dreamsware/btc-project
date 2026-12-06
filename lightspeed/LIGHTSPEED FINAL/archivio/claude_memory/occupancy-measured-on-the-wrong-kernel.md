---
name: occupancy-measured-on-the-wrong-kernel
description: "The 156-reg / 33%-occupancy diagnosis blames kernelA_walk_batch<16>, which never runs; the live kernel is kernelA_rcstyle16 and it is capped by shared memory, not registers"
metadata:
  node_type: memory
  type: project
---

Measured on the GPU box 30/08/2026 against the shipped `lightspeed_core` (v11.12), by reading
`cuobjdump -res-usage` rather than trusting the startup banner.

**Which kernel actually runs.** The switch is `KANGAROOS_PER_THREAD` (`batch_K`) in main.cu:
K in {8,12,16,24,32,64} dispatches to a `kernelA_rcstyle<K>` variant. Every config in the project
(`config.txt`, `config_selftest_48.txt`, `config_kvalidate_76.txt`) sets K=16, so the live kernel is
**`kernelA_rcstyle16`**. Both runs confirm it in their own logs:
`[GPU 0] rcstyle mode (K=16): split buffers skipped`. `kernelA_walk_batch<16>` is never launched.

**Why the wrong kernel got blamed.** `[REGS-LINKED]` in kernels/kangaroo_kernels.cu:3667 is an
unconditional **census of all kernels**, not a statement of which one is running. It prints
walk_batch<8/16/24>, soa, regwave, rcstyle and rcstyle8 — and **not rcstyle16**. So the register
count of the kernel that actually runs was never printed at all, and `walk_batch<16>: 156 regs` was
read as if it were the measurement.

**Real numbers (cuobjdump on the binary):**

| kernel | REG | SHARED | STACK | runs? |
|---|---|---|---|---|
| `kernelA_rcstyle16` | **126** | **40960** | 2472 | **yes** |
| `kernelA_walk_batch<16>` | 156 | 32768 | 3272 | no |
| `launch_kangaroo_mega_kernel` | 126 | 0 | 720 | no |

**The 33% occupancy figure is derived from a third kernel.** `compute_sm_occupancy()`
(kernels/occupancy_utils.cu) calls `cudaOccupancyMaxActiveBlocksPerMultiprocessor` on
`launch_kangaroo_mega_kernel` with dynamic shared = 0. That kernel has SHARED:0, so the shared-memory
limit is not modelled at all. The printed 33.3% happens to be right for rcstyle16, but by
coincidence, and it would silently stop being right if either kernel changed.

**The binding constraint on rcstyle16 is SHARED MEMORY, not registers.** On the 3080 (cc 8.6:
65536 regs/SM, 102400 B shared/SM, 1536 threads/SM) with 256-thread blocks:
- registers: 126 -> 128 granularity x 256 = 32768 -> 65536/32768 = **2 blocks/SM**
- shared: 102400/40960 = **2 blocks/SM**
- 2 x 256 = 512 of 1536 threads = **33.3%**

So cutting registers alone buys nothing: 3 blocks needs 3 x 40960 = 120 KB > 100 KB available.
**3 blocks/SM (50%) requires BOTH regs <= 80 AND shared <= ~34 KB.**

**And the shared size is compile-time.** It comes from
`__shared__ Point_Device_Affine s_jump[MAX_JUMP_TABLE_SIZE]`, so lowering `JUMP_TABLE_SIZE` in a
config does **not** shrink it — run48 used JTS=256 and still linked SHARED:40960. Only lowering
`MAX_JUMP_TABLE_SIZE` and rebuilding changes it.

The one honest signal in the perf panel remains **142 W of a 320 W TDP**: the card really is
stalling, so there is real headroom — just not where the plan pointed.

**Why:** LAVORO_PER_BTC.txt task 3 proposes "156 -> ~90 regs to double occupancy". Applied as
written it would optimise a kernel that never executes, and even done correctly on rcstyle16 it
would gain nothing on its own.

**How to apply:** before any occupancy work, fix the instrumentation first — add rcstyle16 to the
`[REGS-LINKED]` census and point `compute_sm_occupancy()` at the kernel actually dispatched, passing
its real shared usage. Then re-measure. Supersedes the kernel attribution in
[[lightspeed-throughput-baseline]].
