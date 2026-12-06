---
name: total-hops-is-a-host-side-fiction
description: "Total Hops e' calcolato dall'host come kangaroos x max_hops, non misurato: ogni blocco uscito in anticipo e' contato per intero, quindi GH/s e K_effective sono gonfiati 3,1x sul self-test"
metadata:
  type: project
---

**`main.cu:2153`:**

```c
hops_this_round += (double)gpus[g].kangaroos * (double)config.max_hops;
```

Nessuno chiede alla GPU quanti passi siano stati fatti. Quando un round finisce su una collisione,
i blocchi non ancora avviati escono al passo 0 (`if (*d_collision_found) goto writeback_rc;`) ma
vengono contati come se avessero camminato per intero. Vedi
[[wild-kangaroos-produce-almost-no-dps]].

## Quanto vale l'errore (self-test 48 bit, misurato 30/08/2026)

I contatori DP introdotti in v11.15 danno una stima onesta, perche' un DP capita in media ogni
`DP_MODULUS` passi: `hop_reali ~= (dp_tame + dp_wild) * DP_MODULUS`.

```
RUN A  DP_MODULUS=1024,  180.0 s
  hop reali stimati  = (49.649.474 + 48.510) x 1024 = 5,089e10
  hop dichiarati     = 19.281.408 x 8192           = 1,580e11
  gonfiaggio         = 3,10x
  throughput  dichiarato 0,882 GH/s  ->  reale 0,283 GH/s
  K_effective dichiarato 13314       ->  reale 4291

RUN B  DP_MODULUS=2^20,   33.7 s
  hop reali stimati  = 5,028e10
  throughput  dichiarato 4,691 GH/s  ->  reale 1,492 GH/s
```

## Il terzo dato, il piu' utile

Stesso cammino, sola differenza la densita' dei DP: **180,0 s contro 33,7 s**. Il percorso
DP -> inserimento in tabella hash -> due lookup GLV costa **5,3x il cammino stesso**.

Con i DP radi il tasso reale e' **1,49 GH/s**, non 0,28. Normalizzato per SM e clock
(1490/68/1,594 = 13,7 contro 44,95 di RCKangaroo) siamo **~3,3x dietro, non 5,5x**: parte del
divario che attribuivo al kernel era il costo del percorso DP.

Da non fraintendere: su una configurazione reale a 135 bit `DP_MODULUS` viene auto-dimensionato a
~2^46, i DP diventano rarissimi e quel costo sparisce da solo. **Il numero da confrontare col
riferimento e' 1,49 GH/s**, non 0,28. Vedi [[lightspeed-throughput-baseline]].

**Why:** finche' gli hop restano un'assunzione, ogni cifra derivata — GH/s, K_effective, le stime
di anni per il #135 — e' sbagliata dello stesso fattore, e lo e' in modo invisibile.

**How to apply:** sostituire il conteggio fittizio con la stima dai contatori DP, che l'host gia'
legge dal round v11.15. Costo zero: nessun contatore nel kernel, nessuna pressione sui registri
(il kernel vivo e' a 126 su un tetto di 128 — vedi [[occupancy-measured-on-the-wrong-kernel]]).
