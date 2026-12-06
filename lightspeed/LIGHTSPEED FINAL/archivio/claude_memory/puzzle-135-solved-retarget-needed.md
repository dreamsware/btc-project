---
name: puzzle-135-solved-retarget-needed
description: "Puzzle #135 was solved on 2026-07-28; Lightspeed's config.txt still targets it and must be repointed to #140"
metadata: 
  node_type: memory
  type: project
  originSessionId: 704d7f05-bab1-4a84-8291-89b185abf1f3
  modified: 2026-08-29T15:51:30.013Z
---

Bitcoin Puzzle #135 was solved and swept on **28 July 2026, 08:20:16 UTC** (block 959946,
tx `817535430c600810080662dd425a2e335f771effd950d28fc443bce4a92fa812`), from
`16RGFo6hjq9ym6Pj7N5H7L1NR1rVPJyw2v` to `1Prestige1zSYorBdz94KA2UbJW3hYLTn4`. Verified on-chain:
the scriptSigs expose the target pubkey `02145d26…8d1e16` with valid ECDSA signatures, so the
key was genuinely recovered. The same `1Prestige…` address had collected puzzle #130 in
September 2024 — same entity. RetiredCoder's GitHub bio claims #120, #125, #130, #135.

**The private key was NOT published** — btcpuzzle.info shows it for 115/120/125/130 but leaves
#135 empty. So there is no ready-made 135-bit test vector. Beware: a key
`0000…060f4d11574f5deee49961d9609ac6` sometimes gets misattributed to #135 by scrapers — it is
puzzle **#115**, wrong bit-length, do not use it as a test vector.

`config.txt` in the project still points at the #135 pubkey. Next kangaroo-attackable target is
**#140**: 14 BTC, pubkey `031f6a332d3c5c4f2de2378c012f429cd109ba07d69690c6c701b6bb87860d6640`,
range `8000…000` … `ffff…fff` (35 hex digits).

**Do not retarget before the distance-width fix is verified** — at 140 bits any distance
truncation is worse than at 135. See [[lightspeed-remaining-work]] and
[[rckangaroo-reference]].

**Why:** burning GPU months on a dead target is the single most expensive mistake available here,
and the missing private key kills the "validate against the known #135 answer" plan.

**How to apply:** when work resumes on targeting, confirm the current `PUBLIC_KEY` in config.txt
before any long run; generate a synthetic known-key target instead of waiting for the #135 key.


**Aggiornamento 30 agosto 2026.** La chiave privata del #135 NON e' piu'
inedita: e' pubblicata, ed e' stata verificata in
[[puzzle-dataset-160]] (indirizzo derivato coincidente e pubkey coincidente con
quella esposta dalla catena). Sta in
/srv/condivisa/PUZZLE_DATASET/dati/puzzles_dataset.csv, riga 135.
Il config.txt punta ancora al #135: il retarget resta da fare, e i bersagli
sensati sono quelli con la pubkey gia' esposta — #140, #145, #150, #155, #160 —
perche' senza pubkey il kangaroo non parte.
