---
name: lightspeed-version-branches
description: "Which Lightspeed copies exist on disk, how they relate, and that 12.8 is the client/server branch of the same core"
metadata: 
  node_type: memory
  type: project
  originSessionId: 704d7f05-bab1-4a84-8291-89b185abf1f3
  modified: 2026-08-29T20:09:50.777Z
---

**SUPERSEDED 19/09/2026: the master is now `~/Scrivania/LIGHTSPEED` (v11.26), see [[lightspeed-definitive-tree]]. The share is empty; 12.8 was merged into it. Read the rest as history.**

**MASTER COPY (since 29/08/2026): `/srv/condivisa/LS_v.11.8 multigpu` on the GPU box
`dreamsware-btc8A`**, reachable from Windows as `\\192.168.1.156\Condivisa\LS_v.11.8 multigpu` —
the same files, so edits made on the Linux box are visible through the share.

The Windows copy at `C:\Users\fabio\Desktop\JEFF\FABIO\LS_v.11.8 multigpu` is now **STALE**: the
build on the box changed `kernels/kangaroo_kernels.cu` (the `kang_id` signature fix), `Makefile`
and `lightspeed.sh` (libsecp256k1 path).

**Willy's standing instruction (29/08/2026): from now on work ONLY on the share.** He takes a copy
to the Desktop himself now and then, as a backup. So: never edit the Desktop copy, and if the two
disagree the share wins. The session's cwd is still the Desktop path, so paths must be written out
in full — `\\192.168.1.156\Condivisa\LS_v.11.8 multigpu\...` — rather than relying on the working
directory.

Under `C:\Users\fabio\Desktop\JEFF\FABIO\` there are several parallel copies of the same solver.
They are **not** a version history — they are live branches that share the same code and therefore
the same bugs:

- `LS_v.11.8 multigpu` — the single-machine multi-GPU line. Patched to **v11.9** (fingerprint,
  distance, collision records, DP sizing, GLV orbit, self-test). Now stale; see above.
- `LS_v12.8 multiclient` — **the same solver as 11.8, extended to multi-PC client/server.** Not a
  successor: a branch. Confirmed to carry the identical `fingerprint` / `dist_lo` / `dist_hi`
  layout, the same `min_dp = 50.0 * ...` safety factor, and the same dead #135 target.
- `lightspeed_multigpu_v11.8 (Copia)` — 571 MB, i.e. it contains checkpoint `.bin` files. Those
  hold **truncated distances** and are worthless; checkpoint format v2 rejects them by design.
- `lightspeed_multigpu_v11.5 (Copia 2)` — older copy.

Line numbers differ slightly between copies (e.g. `min_dp` is at line 75 in 11.8, line 80 in 12.8),
so the fixes must be **re-applied**, never copied file-over-file.

**Critical for the 12.8 client/server branch:** `DPExportEntry` grew from 32 to 56 bytes with the
128-bit fingerprint / 256-bit distance fix. If that struct is sent over the network between client
and server, the wire format changed — a patched server talking to an unpatched client would
misparse every DP silently. Client and server must be upgraded together, which is exactly what the
version stamp is for. See [[bump-version-every-update]].

**Why:** work done in one copy does not propagate, and a fix verified in one branch can be silently
absent in the branch actually running.

**How to apply:** before analysing or patching, confirm which copy is the live one; when porting,
re-apply edits against that tree's own line numbers and re-run the desk check.
