---
name: kvalidate-76-never-completed
description: "Task 2 (K_effective validation on the 76-bit known key) was launched on 29/08 but died just after the banner — no [K_MEASURE], no key, the measurement does not exist yet"
metadata:
  node_type: memory
  type: project
---

`LAVORO_PER_BTC.txt` task 2 ("gia' pronto, basta lanciarlo") is **not done**, despite `run76.log`
and `run76.stdout.log` existing on the share and looking like output.

What the two files actually contain (checked 30/08/2026):

- `run76.stdout.log` stops at the ASCII banner. No `[K_MEASURE]`, no `Private Key`, no perf panel.
- `run76.log` (stderr) gets as far as `[PRE-WALK]` and ends mid-diagnostic on
  `actual_x_lo=0xbbef1c480a554021 expected_x_lo=0x667b634d600f9088 ... MISMATCH (note: Z may not be 1)`.
- `success.txt` still holds the **48-bit** self-test result (`db22d0e56040`), not a 76-bit one.

So the run was started and interrupted; the dates line up with the box going down (the 7.0.0-30
kernel panic, repaired 30/08 — see the machine handover `SITUAZIONE.txt` on the share root).

What DID get printed before it stopped is still useful and is the auto-sizer's own prediction:

```
[DP_SIZING] range=75 bit  sqrt(N)=1.374e+11  DP_MODULUS=2^13
[DP_SIZING] DPs at solve=1.929e+07  table fill=28.7%  kangaroos=4194304
[DP_SIZING] overhead ratio=0.250  ->  K_effective=1.40  (SOTA=1.15)
[DP_SIZING] kangaroo count capped 8249328 -> 4194304 to hold the ratio
```

That is the **predicted** 1.40, matching what alpha expected. The **measured** `[K_MEASURE]` — the
whole point of the exercise — was never reached.

**Why:** the two log files are easy to mistake for a completed run, and reporting the predicted
`K_effective=1.40` as if it were measured would answer alpha's question with a number that proves
nothing. The self-test's `K_effective=13314` is likewise an artefact, not a regression
(see [[selftest-48-does-not-exercise-dp-sizing]]).

**How to apply:** re-run `./lightspeed config_kvalidate_76.txt 2> run76.log` on the box — expected
~5 min at 0.9 GH/s — and report `[DP_SIZING]`, `[K_MEASURE]`, `[DP_GEN]` and `success.txt`. Keep
MAX_HOPS at 1024 for the first pass, as alpha specified, so DP overflow cannot skew the measurement.
