---
name: varianza-p70-e-9x-sulla-stessa-config
description: Sul puzzle 70 la stessa identica configurazione varia 9,2x fra corse — qualsiasi taratura piu' piccola di cosi' non e' misurabile con una manciata di run
metadata:
  type: project
---

Misurato il 4-5 settembre 2026. Tutte le corse sul #70 con **configurazione
identica** (branco 2.228.208, DP 2^22, hash 2^24, stesso binario):

```
128,6  137,0  160,7  169,6  465,7  771,0  1176,7
n=7   mediana 169,6 s   spread 9,2x
```

Le prime quattro vengono dal test dei fattori, le ultime tre dalla conferma. Non
e' una regressione del codice: la v11.25 sul #60 fa mediana 31,8 s contro i ~34 s
della v11.24, stessa config da entrambe le parti.

## Cosa ha rotto

Il test dei fattori sul #70 (3 bracci x 4 corse, ordine randomizzato) dava
auto 257,0 s / branco tagliato 148,8 s / branco+DP 129,6 s, cioe' **1,73x dal
solo branco**, con U=12/16 sul tempo e 15/16 sul K. Sembrava solido. Non lo era:
le quattro corse del braccio buono erano semplicemente la parte stretta della
distribuzione, e la coda le ha smentite.

**Ho scritto quel 1,73x nel changelog della v11.25 come se fosse misurato. E'
stato corretto**: il cap del branco resta, ma per principio — un branco illimitato
e' sbagliato al crescere del range, e RCKangaroo alloca 2.228.224 canguri a
qualsiasi range, lo stesso numero a cui siamo arrivati noi. Nessuna velocita'
dichiarata.

**Why:** la distribuzione del tempo di soluzione del kangaroo ha coda pesante, e
la varianza relativa non si stringe col crescere del problema se il branco resta
fisso. Sul #60 la stessa lezione era apparsa come griglia piatta
([[griglia-branco-dp-e-piatta]]): spread fra celle 2,68x contro rumore interno
fino a 2,97x.

**How to apply:** per risolvere un effetto di questa taglia su un range di 69 bit
servono **15-20 corse per braccio**, non 4 — ore per braccio. Prima di annunciare
un guadagno, chiedersi se supera il rumore; e quando quattro campioni sembrano
netti, sospettare. Le uniche misure di stanotte che reggono sono quelle dove il
rapporto era grande rispetto al rumore: il 6,5x dell'auto-sizer sul #60
([[autosizer-dp-era-il-difetto-piu-grosso]], binario pre-fix stabilissimo a
0,173-0,174 GH/s) e il divario con RCKangaroo.
