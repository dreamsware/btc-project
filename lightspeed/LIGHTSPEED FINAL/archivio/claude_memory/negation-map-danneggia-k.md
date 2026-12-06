---
name: negation-map-danneggia-k
description: la negation map PEGGIORA K del 27% — confermato su 800 coppie intrecciate, 10 semi, 20 combinazioni su 20
metadata:
  type: project
---

> **SUPERATA dal Blocco G (3 settembre 2026).** Il danno era un artefatto della
> taratura dei salti: con `step_base + 1` la negation map pareggia invece di
> peggiorare (K 1,73 contro 1,72). Vedi [[blocco-g-salti-mal-tarati]].

A/B **intrecciato** (due binari costruiti prima, poi alternati chiave per chiave)
del 1 settembre 2026, 60 chiavi casuali, config 393.216 canguri / DP=8:

    negation map ACCESA   media 2,871   mediana 2,888
    negation map SPENTA   media 2,221   mediana 1,724
    differenza appaiata -0,651 +- 0,282   t = -2,31   SIGNIFICATIVA
    guadagno della simmetria: 0,750x   IC95 [0,613 - 0,918]
    aiuta solo in 15 chiavi su 60

**Why:** non e' una sorpresa alla luce della tassonomia di RetiredCoder: il metodo
mirror con gestione dei cicli **ingenua** degrada. Lui misura K=2,60 a 56 bit con
la gestione semplice contro 1,16 con quella avanzata. Noi paghiamo il costo dei
cicli introdotti dalla simmetria e non incassiamo il beneficio, perche' la fuga
non funziona ([[cicli-sterili-tre-difetti]]): risultato, perdita netta del 33%.

**How to apply:** finche' non esiste una gestione dei cicli funzionante,
**spegnere la negation map e' un guadagno immediato di 1,33x**, e costa una riga:
`#define DISABLE_NEGMAP_AB_TEST 1` in kernels/kangaroo_kernels.cu:57.
Ribalta anche il valore del lavoro sul punto 7: non e' "un miglioramento che non
otteniamo" ma "un danno che subiamo". Partendo da 2,22 (simmetria spenta), una
gestione dei cicli che funzioni dovrebbe portare verso l'1,3 del mirror: 1,7x
invece di 1,2x.
La misura precedente che dava "1,000x, IC95 +-0,5%" era invalida: i due bracci
distavano tre ore e uno dei due aveva girato col binario sbagliato. Vedi
[[misura-K-non-riproducibile-fra-sessioni]].


**Confermato su larga scala il 1 settembre 2026** (campagna, blocco AB):
800 coppie intrecciate, 10 semi della tabella dei salti x 2 dimensioni (256/512),
40 chiavi ciascuna.

    K simmetria ACCESA  3,152  (mediana 2,949)
    K simmetria SPENTA  2,505  (mediana 1,965)
    differenza appaiata -0,647 +- 0,104   t = -6,20
    guadagno della simmetria 0,786x   IC95 [0,736 - 0,840]

**Tutte e 20 le combinazioni seme x dimensione mostrano la penalita'**, da 0,676x
a 0,877x: nessuna eccezione. Non era un artefatto del seme 12345.
