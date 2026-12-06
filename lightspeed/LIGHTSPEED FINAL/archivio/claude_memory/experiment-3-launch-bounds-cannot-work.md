---
name: experiment-3-launch-bounds-cannot-work
description: "The uncompiled 23:20 edit of 29/08 is __launch_bounds__(256,3) on kernelA_rcstyle16 — it cannot raise occupancy because shared memory, not registers, caps the kernel at 2 blocks/SM"
metadata:
  node_type: memory
  type: project
---

`kernels/kangaroo_kernels.cu` on the share carried an edit dated **29/08/2026 23:20** that was never
compiled: the build (`kangaroo_kernels.o` 23:10, `lightspeed_core` 23:11) predates it, and the box
went into the kernel-panic loop at 23:23 — three minutes later. `run76` was launched at 23:19 and
died in that crash, so it ran the **pre-edit** binary.

**What the edit is.** The K=16 wrapper alone was retuned:

```c
// K=16 wrapper: 256 threads, 3 blocks/SM target [EXPERIMENT #3]
__global__ __launch_bounds__(256, 3)
void kernelA_rcstyle16(...)
```

Every other `rcstyle` wrapper stays at `(256, 2)` or `(256, 1)`. Only the kernel that actually runs
(all configs use `KANGAROOS_PER_THREAD=16`) was changed. Identifying it took a same-flags recompile
compared against the 23:10 object: register counts inside `-rdc=true` objects are pre-link and shift
with the `-gencode` set, so a single-arch rebuild produces false differences everywhere. With
identical flags only one kernel moves meaningfully — `kernelA_rcstyle16`, **3208 -> 3312 SASS
instructions (+104)** and **122 -> 80 registers**. More instructions on fewer registers is the
signature of a tightened launch bound, not of new logic.

**Why it cannot work.** Queried on the box's own RTX 3080 (cc 8.6: 65536 regs/SM, 102400 B
shared/SM, 1536 threads/SM), for 256-thread blocks and rcstyle16's 40960 B of static shared:

| regs | registers allow | shared allows | actual | occupancy |
|---|---|---|---|---|
| 126 (before) | 2 blocks | 2 blocks | **2** | 33.3% |
| 80 (EXPERIMENT #3) | 3 blocks | **2 blocks** | **2** | **33.3%** |

The bound frees registers for a third block that shared memory can never admit — 3 x 40960 = 120 KB
against 100 KB per SM. Occupancy is unchanged and the kernel is left register-starved.

Raising occupancy on this kernel requires **both** regs <= 80 **and** shared <= ~34 KB. The shared
comes from `__shared__ Point_Device_Affine s_jump[MAX_JUMP_TABLE_SIZE]`, which is compile-time, so
lowering `JUMP_TABLE_SIZE` in a config does nothing — only lowering `MAX_JUMP_TABLE_SIZE` does.

**Why:** the edit looks like a harmless tuning constant and would be easy to rebuild and ship
unnoticed; it is a pure cost. It also shows the occupancy work was already being attempted from the
wrong end — see [[occupancy-measured-on-the-wrong-kernel]].

**How to apply:** revert rcstyle16 to `__launch_bounds__(256, 2)` unless a measurement says
otherwise, and pair any future launch-bound change with the shared-memory budget in the same edit.
