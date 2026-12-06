---
name: lightspeed-remaining-work
description: The two architectural items deferred after the false-positive fixes — reusable tame tables and a persistent DP store
metadata: 
  node_type: memory
  type: project
  originSessionId: 704d7f05-bab1-4a84-8291-89b185abf1f3
  modified: 2026-08-29T15:52:01.357Z
---

After fixing the two false-positive causes (128-bit fingerprint, 256-bit distance) and adding the
GLV orbit tag plus the K_effective measurement, two items were deliberately **not** done. Both are
architectural, not patches.

**3. Reusable tame tables (RCKangaroo's `-tames`).** Tame kangaroos depend only on the *range*,
not on the target pubkey. Today Lightspeed's checkpoint saves one hunt tied to one target.
Separating a range-scoped tame table — generated once, persisted, reloaded across targets — is
what plausibly explains how #135 was closed in ~5 months when 200 GPUs imply 17–22 months of raw
work. See [[puzzle-135-solved-retarget-needed]].

**4. Persistent DP store.** The binding constraint at 135+ bits is DP storage, not DP bits.
With `DP_MODULUS` auto-picked at ~2^46 the run needs ~5.2M DPs, which fits VRAM (~8% of the table)
so the 85% wipe never fires — but the cost is an overhead ratio of 2, i.e. ~40–50% extra
operations. RCKangaroo caps dp at 32, which at 135 bits would mean ~4×10^10 DPs (terabytes) — only
viable with DPs on disk plus precomputed tames. The lever is therefore **where DPs live**, not how
many bits the mask has: give DPs a persistent host/disk store, then dp can drop and the overhead
disappears.

**Why:** these are the only remaining gaps between Lightspeed and the state of the art once
correctness is restored; both change the architecture, so they need a deliberate decision rather
than an incremental edit.

**How to apply:** treat them as separate projects. Do not lower `DP_MODULUS` toward 32 while the
DP table is still VRAM-resident and wiped — that trades a working configuration for an
unstorable one.
