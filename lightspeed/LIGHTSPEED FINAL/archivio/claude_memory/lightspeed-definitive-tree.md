---
name: lightspeed-definitive-tree
description: LIGHTSPEED on the Desktop is the single definitive Lightspeed tree (v11.26): 11.25 solver + client/server, relocatable; the older LS_v* folders are now history
metadata:
  type: project
---

On 19/09/2026 Willy asked for ONE definitive copy that also does client/server, works always and
can be moved anywhere. Built as `~/Scrivania/LIGHTSPEED` on btc (v11.26, see `include/version.h`
changelog and `LEGGIMI.md` in the folder). Built from `LS_v.11.80 multigpu` (the live 11.25 master)
plus the network layer of `LS_v12.8 multiclient`, ADAPTED not copied: 12.8 sent full affine X and
128-bit distances with GLV 3x lookup on the server; 11.25's DP export is already canonical, so the
wire entry is now the solver's own 56-byte `DPExportEntry` (fp_lo, fp_hi, dist[4]) and the server
resolves on CPU with the solver's 12-candidate logic. No kernel change.

Design points that are easy to get wrong:
- Only the K=64 branch and the multi-GPU tail stream DPs to the CPU; the default K=16 path never
  did. Network mode therefore reuses the `num_gpus > 1` tail block (`|| network_mode`), and the
  standalone `USE_CPU_HASH_ONLY=1` is still dead code for K=16 (verified, no DP ever streamed).
- DP export buffer = 262144 slots per GPU per round: DP_MODULUS must be >= herd*MAX_HOPS/100000.
- Every client needs the SAME jump-table seed; the server generates one if it is 0.
- Client lattice is shifted by client_id/1024 stride so clients never share a start point.
- After a solution the server keeps sockets open and answers with the key; closing at once RSTs
  the client and destroys the unread SOLUTION_FOUND (this bug happened).
- The old Makefile had NO header dependencies (editing version.h rebuilt nothing); now -MMD -MP.

**Verified 19/09/2026:** standalone 48-bit -> db22d0e56040; server+1 client and server+2 clients on
localhost solve, verify and stop cleanly. **NOT verified:** clients on other machines, multi-GPU
clients, any range >= 60 bit over the network, the relocation test if not recorded in LEGGIMI.md.

The share `/srv/condivisa` is EMPTY since 19/09 (Willy moved its folders to the Desktop, see
[[memory-master-is-the-share]]). `LS_v.11.8/11.9/11.80/12.8` and BACKUP-btc-20260830 are history;
deleting them needs Willy's OK. Supersedes the master-copy paragraph of [[lightspeed-version-branches]].
