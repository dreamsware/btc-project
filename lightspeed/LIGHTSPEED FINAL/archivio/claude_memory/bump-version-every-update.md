---
name: bump-version-every-update
description: "Lightspeed's version lives in include/version.h and must be bumped on every update — Willy's standing rule"
metadata: 
  node_type: memory
  type: feedback
  originSessionId: 704d7f05-bab1-4a84-8291-89b185abf1f3
  modified: 2026-08-29T17:17:16.709Z
---

Willy's standing instruction: **bump the version on every update to Lightspeed.**

The version is defined once in `include/version.h`:

```c
#define LIGHTSPEED_VERSION "11.9"
```

and is read from there by everything else — `main.cu` prints it at startup and writes it into
`success.txt`, and `lightspeed.sh` greps it out of the header for its banner. Never hard-code the
number anywhere else, or the copies drift apart.

`version.h` also carries the CHANGELOG block. Add the entry in the same edit as the bump, not
afterwards.

Convention: MAJOR.MINOR — bump MINOR for any solver change, MAJOR only for an architectural break.
11.8 was the multi-GPU baseline; 11.9 is the first version with the collision-correctness and
DP-sizing fixes.

**Why:** two runs whose logs disagree are impossible to tell apart without a version stamp, and
this project has several parallel copies on disk (11.5, 11.8, 12.8) carrying the same code with
the same bugs — see [[lightspeed-version-branches]].

**How to apply:** every time solver code changes, edit `include/version.h` first: bump
`LIGHTSPEED_VERSION`, `LIGHTSPEED_VERSION_MINOR`, update `LIGHTSPEED_VERSION_NOTE`, and add the
changelog lines.
