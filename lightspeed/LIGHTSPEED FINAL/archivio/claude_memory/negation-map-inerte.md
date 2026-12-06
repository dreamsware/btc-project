---
name: negation-map-inerte
description: la negation map nel kernel non rende nulla (1,000x su 60 chiavi appaiate) e non costa nulla (0,3% di throughput) — il ripiegamento e' gia' incassato dal range dimezzato
metadata:
  type: project
---

A/B misurato il 31 agosto 2026 sulla configurazione pulita (393.216 canguri,
DP=8), 60 chiavi casuali **identiche** per entrambi i lati, confronto appaiato:

    simmetria ACCESA   K medio 2,221  mediana 1,743
    simmetria SPENTA   K medio 2,219  mediana 1,714
    differenza appaiata -0,002 +- 0,006   t = -0,36
    guadagno moltiplicativo 1,000x   IC95 [0,995x - 1,005x]

    throughput  accesa 1,341 GH/s   spenta 1,337 GH/s   (0,3%, rumore)

**Why:** l'interruttore `DISABLE_NEGMAP_AB_TEST` (riga 57 di
kernels/kangaroo_kernels.cu) spegne davvero il ripiegamento — la negazione di y
sta DENTRO la guardia, verificato leggendo il codice a riga 1799. Gli hop
differiscono dell'1-3% per chiave, quindi la camminata cambia; semplicemente non
migliora. Il motivo e' che il beneficio della simmetria e' gia' incassato a
monte: `main.cu:571-584` dimezza l'intervallo (`mid_key`, `half_range`,
`[SYMMETRY]`) e dimensiona i salti su `sqrt(half_range)`. Canonicalizzare y
sopra a questo non aggiunge niente. Il conto torna: metodo classico su intervallo
dimezzato, misurato contro sqrt(intervallo pieno), da' 2,10 x 0,707 = 1,48
contro la nostra mediana 1,74.

**How to apply:** non toccare la negation map, in nessuna direzione: e' neutra.
E soprattutto non ripetere l'errore di misurarla sulla configurazione che
traboccava — li' dava un falso 1,34x. Il divario che resta verso SOTA v2 (1,15)
e' 1,93x sulle medie e 1,51x sulle mediane, e viene dalla struttura a classi di
equivalenza del metodo di RetiredCoder, non da questo pezzo: va studiata dalla
sua ricerca, non indovinata. Vedi [[config-ottima-393k-dp8]].
