---
name: griglia-branco-dp-e-piatta
description: La superficie branco x DP sul puzzle 60 e' piatta dentro il rumore — l'auto-sizer sta gia' sulla cella migliore; il "2,5x ancora sul tavolo" veniva da corse singole e non regge
metadata:
  type: project
---

Campagna del 4 settembre 2026: 3 branchi x 3 DP x 3 ripetizioni = 27 corse sul
puzzle #60, **ordine randomizzato** su tutte le corse (invece di raffreddare
prima di ognuna, che costava 4 minuti a corsa e non toglieva la deriva).
Hash capacity fissa a 2^24. Tutte e 27 hanno recuperato la chiave giusta.

```
TEMPO MEDIANO (s)
 branco        2^16            2^17            2^18
 1.11M    32,7 (24-40)    20,5 (20-32)    27,5 (17-28)
 2.23M    46,9 (45-50)    33,4 (17-50)    40,5 (32-41)
 4.46M    30,6 (28-66)    25,3 (21-26)    54,9 (20-55)
```

- spread fra cella migliore e peggiore: **2,68x**
- rumore DENTRO la stessa cella: fino a **2,97x**, mediana 1,66x

**Lo spread fra celle e' dello stesso ordine del rumore interno**: con 3
ripetizioni la griglia non risolve nessun ottimo e la classifica e' in buona
parte rumore. E la cella migliore (1,11M / 2^17) e' **esattamente quella che
l'auto-sizer sceglie gia' da solo** (999.984 canguri, DP 2^17).

**Why:** ritratta la mia stessa affermazione della notte precedente, che ci
fossero "2,5x ancora sul tavolo" nel dimensionamento. Veniva dal confronto
939 s (auto) contro 371 s (a mano) sul #70 — **due corse singole**. Con questa
varianza non significa niente. Vedi [[autosizer-dp-era-il-difetto-piu-grosso]]:
il 6,5x misurato li' regge perche' era interlacciato e ripetuto e perche' il
binario pre-fix era stabilissimo; il residuo stimato no.

**How to apply:** su questa macchina, qualsiasi effetto piu' piccolo di ~3x sul
tempo di soluzione richiede molte piu' di 3 ripetizioni per essere visto. Prima
di annunciare un guadagno, chiedersi se supera il rumore. La regola pratica che
ha retto tutta la campagna: interlacciare o randomizzare l'ordine, ripetere, e
confrontare mediane — mai corse singole in sequenza.
