---
name: config-ottima-393k-dp8
description: la configurazione migliore misurata e' 393.216 canguri con DP=8 — K medio 2,221 (mediana 1,743), ottima anche per throughput
metadata:
  type: project
---

Misurato il 31 agosto 2026 sul self-test 48 bit, 60 chiavi casuali per
configurazione, binario v11.19 invariato:

    786.432 canguri, DP=4    K medio 3,503  mediana 3,181   (la tabella trabocca)
    393.216 canguri, DP=8    K medio 2,221  mediana 1,743   t = 3,81, differenza reale
    196.608 canguri, DP=16   K medio 2,666  mediana 1,997

Config: TAME_SEEDS=131072, WILD_KANGAROOS=262144 (rapporto 1:2, misurato
migliore di 1:1 e 1:3), KANGAROOS_PER_THREAD=8, DP_MODULUS=8.

**Why:** con 786.432 canguri e DP=4 un round a K~3 genera oltre 10 milioni di
DP contro 8.388.608 di capacita' della tabella: sopra K≈2,8 la tabella si riempie,
viene azzerata e butta i DP tame accumulati. Circa meta' dei run ci finiva, ed e'
quella la coda destra pesante che avevamo scambiato per cicli sterili. Il
sovraccarico `n*DP/sqrt(N)` resta 0,265 in entrambe, quindi il guadagno viene
tutto dal non traboccare. La stessa configurazione e' anche al punto di
saturazione del throughput (1,370 GH/s), quindi non c'e' compromesso fra K e
velocita': [[throughput-satura-a-136-blocchi]].

**How to apply:** regola di dimensionamento — scegliere DP in modo che
`K_atteso * sqrt(N) / DP` resti sotto la capacita' della tabella con margine
(K_atteso va preso alto, 3, non 2), e poi il numero di canguri in modo che
`n * DP / sqrt(N)` resti sotto ~0,3. Le due condizioni insieme legano il branco
alla capacita' della tabella, non alla VRAM: vedi [[herd-size-was-the-K-bug]].
