---
name: occupancy-is-not-the-lever
description: alzare l'occupancy del kernel peggiora il throughput di 3x; il 33% con 126 registri e' il punto di lavoro giusto, non un difetto
metadata:
  type: project
---

Misurato il 31 agosto 2026 su rcstyle8, self-test 48 bit, bersaglio senza
soluzione (throughput puro, DP=2^20, 786.432 canguri):

    blocchi/SM   registri   occupancy   GH/s
        2          126        33%       1,374   <- baseline, il migliore
        3           80        50%       0,461
        4           64        67%       0,508

Monotona al ribasso. Ogni registro tolto costa piu' di quanto rendano i thread
in piu': il ciclo interno spilla e lo spill si paga a ogni istruzione.

**Why:** avevo l'ipotesi opposta, basata sul fatto che la memoria locale sembrava
gratis (K=8 con 1464 B e K=24 con 3480 B danno lo stesso GH/s). Sbagliato aver
messo insieme due cose diverse: gli array `partial_acc[K]` si leggono una volta
per batch, lo spill dei registri e' nel ciclo interno. Il primo e' gratis, il
secondo no.

**How to apply:** non toccare piu' launch_bounds ne' l'occupancy di rcstyle,
e non credere al pannello quando dice "vincolo dominante: SHARED" — registri e
shared danno entrambi 2 blocchi (126x256=32.256 -> 2,03; 40.960 B -> 2,50),
quindi sono i REGISTRI il vincolo piu' stretto.
Vincolo tecnico da ricordare: con `-rdc=true` nvlink impone che il tetto di
registri del kernel sia >= a quello delle funzioni chiamate in altri TU.
`glv_hash_table_lookup` (100 regs) e `industrial_hash_table_insert` (92) stanno
in `kernels/kangaroo_hash.cu`: senza `-maxrregcount` allineato su quel TU,
qualunque `launch_bounds` sotto 100 non linka. Serve ricompilare quel .o a mano
(`rm kernels/kangaroo_hash.o`), perche' make non rileva le modifiche al Makefile.
Il 4,1x che ci separa da RCKangaroo non e' occupancy: e' quante istruzioni costa
un hop. Vedi [[herd-size-was-the-K-bug]] e
[[occupancy-measured-on-the-wrong-kernel]].
