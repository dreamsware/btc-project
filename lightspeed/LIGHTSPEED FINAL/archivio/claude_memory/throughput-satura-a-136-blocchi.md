---
name: throughput-satura-a-136-blocchi
description: il throughput satura a ~1,37 GH/s gia' con 393.216 canguri; oltre non cresce, quindi non serve riempire la VRAM di canguri
metadata:
  type: project
---

Misurato il 31 agosto 2026 (K=8, DP=2^20, bersaglio senza soluzione):

    canguri       thread    blocchi   GH/s
     49.152        6.144       24     0,366
    196.608       24.576       96     1,068
    393.216       49.152      192     1,370
    786.432       98.304      384     1,369
 19.281.408          —          —     1,515

La 3080 ospita 68 SM x 2 blocchi = **136 blocchi residenti**: la saturazione
cade esattamente fra 96 e 192 blocchi, cioe' quando la macchina si riempie.

**Why:** contava perche' la configurazione con K buono (786k canguri) sembrava
dover pagare in throughput rispetto ai 19,3 milioni. Non e' cosi': 24 volte meno
canguri costano il 10% di velocita'. Quindi la configurazione giusta per K e'
anche quasi ottima per il throughput, e non c'e' un compromesso da gestire.

**How to apply:** dimensionare il branco per il K (vedi
[[herd-size-was-the-K-bug]]), non per riempire la VRAM: oltre ~400.000 canguri
non si guadagna niente. E la dimensione del batch non e' una leva: K=8, 16, 24
danno 1,374 / 1,330 / 1,378 GH/s, praticamente identici (K=12 non e' ammesso, il
solver accetta solo 1,2,4,8,16,24,32,64).
