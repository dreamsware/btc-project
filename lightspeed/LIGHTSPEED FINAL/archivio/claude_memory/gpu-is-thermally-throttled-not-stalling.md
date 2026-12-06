---
name: gpu-is-thermally-throttled-not-stalling
description: "The perf panel's 135-144 W reading is sampled between kernels; measured during the kernel the 3080 draws 268 W avg with memory at 83% and SW Thermal Slowdown active, clocks falling 1935 -> 1425 MHz"
metadata:
  node_type: memory
  type: project
---

Measured on the box 30/08/2026 by sampling `nvidia-smi` every 4 s **while** the 48-bit self-test
ran, instead of trusting the panel. 45 samples, 42 of them with the kernel actually resident.

| | Lightspeed panel | measured during kernel |
|---|---|---|
| power | 135 W | **268 W avg, 339 W peak** (limit 340 W) |
| memory utilisation | not reported | **83%** |
| SM clock | not reported | **1935 -> 1425 MHz** (max 2115) |
| temperature | not reported | 58 -> **85 C**, held there |
| fan | not reported | 85% |

`nvidia-smi -q -d PERFORMANCE` during the run: **`SW Thermal Slowdown : Active`**.

**Where the panel's number comes from.** It samples power at the end of a round, when no kernel is
resident. Queried at that same moment externally: 136 W, memory 0%, 66 C — the panel's figure
reproduced exactly. It is an idle reading presented as a load reading.

**This inverts the conclusion in [[lightspeed-throughput-baseline]]**, which read "144 W of a 320 W
TDP (45%)" and concluded *"the card is stalling, not saturated; utilisation percentage is misleading
here, the wattage is the honest signal."* The opposite holds: the card **is** saturated — 268 W,
memory at 83% — and the wattage was the misleading signal. Do not repeat the "the GPU has headroom"
claim.

**Consequence for the optimisation plan.** Occupancy work assumed a half-empty GPU to fill. The GPU
is full and heat-limited: the clock decays ~26% over a three-minute round. Recovering that costs no
code at all. Two runs of the identical binary, identical work (`total_hops=157953294336` both
times), differ by 6% purely on thermals:

- 29/08 23:14, run48: **0.910 GH/s**, 173573 ms
- 30/08 18:40, same code re-linked: **0.856 GH/s**, 184617 ms

Note the desktop now renders on the same 3080 (moved there during the 30/08 repair, see
`SITUAZIONE.txt`), which adds a little heat and load — worth isolating before attributing all of the
6% to ambient.

**Why:** every throughput conclusion so far rests on a power figure that was never a load
measurement, and the cheapest available win was invisible because nothing sampled the GPU while it
was working.

**How to apply:** sample power/clock/memory-utilisation from inside the round, not after it, and put
clock and thermal-throttle state in the perf panel. Before any register or occupancy work, quantify
what holding ~1900 MHz would give. See [[occupancy-measured-on-the-wrong-kernel]] and
[[experiment-3-launch-bounds-cannot-work]].
