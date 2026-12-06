---
name: show-every-command
description: "Willy wants every command and its output shown, never just a summary of what was done"
metadata: 
  node_type: memory
  type: feedback
  originSessionId: af4cb36a-564f-4a8a-9fb1-982f997fa66c
  modified: 2026-08-30T14:01:28.228Z
---

Willy asked, in the middle of a remote repair on btc: **"visualizza sempre quello che fai"**.

Show the actual commands and their real output — not a prose summary of what was run.
When a script is going to run on one of his machines, show its contents before it runs,
not after.

**Why:** he is working across three machines ([[three-claude-instances-map]]) and often
at a bare console with no scrollback, so he cannot check afterwards what was executed.
Seeing the command is how he keeps ownership of what happens on his own hardware, and how
he catches a wrong move before it lands rather than after.

**How to apply:** paste the command block, then the output. For anything that changes
system state on a remote box, print the script first and get a go-ahead before running it.
Keep verification steps in the script itself ("prima" / "dopo" sections) so the effect is
visible in the output rather than asserted by me.
