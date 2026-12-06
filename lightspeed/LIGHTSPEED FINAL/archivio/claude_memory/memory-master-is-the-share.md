---
name: memory-master-is-the-share
description: The authoritative memory copy is claude_memory/ on the share — mirror to it after every memory write
metadata: 
  node_type: memory
  type: feedback
  originSessionId: 704d7f05-bab1-4a84-8291-89b185abf1f3
  modified: 2026-08-29T20:38:08.513Z
---

**UPDATE 19/09/2026: `/srv/condivisa` is empty - Willy moved its folders to `~/Scrivania/`. The memory copy of record is now `~/Scrivania/claude_memory/` (same 63 files at the time); mirror there, not to the share. Inferred, not confirmed by Willy.**

**Willy's standing instruction (29/08/2026): the good copy of the memory is the one on the share,
and it is to be kept trained and current until it fully replaces the local one.**

Technical constraint to work around: the harness loads memory only from
`~/.claude/projects/<project>/memory/` on the local machine. It cannot be pointed at a network
path. So the rule is implemented as a **mirror, not a move**:

1. Write or update the memory file in the local memory directory as usual — that is what gets
   loaded at the next session start.
2. **Immediately copy it to** `\\192.168.1.156\Condivisa\LS_v.11.8 multigpu\claude_memory\`
   (`/srv/condivisa/LS_v.11.8 multigpu/claude_memory/` from the GPU box).
3. Never let a session end with the two out of step. If in doubt, re-mirror the whole folder —
   it is ~21 KB, the copy is instant.

The share copy is the **reference of record**: it is what the GPU box reads, and what survives if
this machine's profile is lost. The local copy is a loading mechanism, not the source of truth.

**Why:** the same divergence already happened with the code — the Desktop copy fell behind the
share after the box edited three files. Memory would diverge the same way, and silently, because
nothing warns you that two memory sets disagree.

**How to apply:** after every Write/Edit to a file under `memory/`, mirror the folder in the same
turn. Mention it only briefly; it is routine, not a deliverable. See
[[lightspeed-version-branches]] for the same rule applied to the code.
