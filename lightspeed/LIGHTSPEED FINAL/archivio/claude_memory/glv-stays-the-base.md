---
name: glv-stays-the-base
description: "User decided GLV endomorphism stays as Lightspeed's base — do not propose removing it"
metadata: 
  node_type: memory
  type: feedback
  originSessionId: 704d7f05-bab1-4a84-8291-89b185abf1f3
  modified: 2026-08-29T15:52:14.372Z
---

Willy decided explicitly: **"la nostra base rimane GLV."** GLV/lambda endomorphism stays in
Lightspeed. Do not propose removing it.

A third-party fork changelog (PSCKangaroo v57) reportedly records *"Removed GPU endomorphism,
cheap second point, XDP per community feedback"* — unverified, and not a reason to follow suit.
RCKangaroo dropped GLV from an architecture that never depended on it; Lightspeed has it as its
base.

**Why:** GLV was previously a liability only because it tripled lookups against an 18-bit-entropy
fingerprint. With the 128-bit fingerprint the three lookups (identity, phi, phi^2) cost
`3·2^-128` in false-match probability — GLV went from multiplying noise to multiplying coverage,
which is what it is for.

**How to apply:** improve GLV rather than remove it. The orbit tag is now recorded in
`d_solution[3]` (0=identity, 1=phi, 2=phi^2) and used to order the resolution candidates. See
[[lightspeed-remaining-work]].
