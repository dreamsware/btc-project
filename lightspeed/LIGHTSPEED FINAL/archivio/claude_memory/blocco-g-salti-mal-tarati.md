---
name: blocco-g-salti-mal-tarati
description: La negation map non danneggiava K, erano i salti mal tarati; step_base +1 porta il braccio simmetrico da K=3,20 a 1,73
metadata:
  type: project
---

Blocco G, notte del 3 settembre 2026, 274 esecuzioni su 300 (delta +2 interrotto
dal reset). Disegno appaiato: 5 tarature di `step_base` x 30 chiavi casuali a 47
bit x due bracci (negation map ON/OFF), stesse chiavi nelle stesse finestre.

K mediano misurato:

```
delta      ON      OFF     rapporto ON/OFF
 -2      26,20    3,16         8,30
 -1       6,89    2,16         3,18
  0       3,20    1,77         1,80   <- taratura attuale
 +1       1,73    1,72         1,01   <- ottimo
 +2       1,88    1,94         0,97   (n=17, parziale)
```

**Il braccio senza simmetria e' quasi insensibile alla taratura (3,16 -> 1,72);
quello con simmetria varia di 15x.** L'ipotesi di partenza era l'opposta — si
pensava che fosse il braccio SENZA simmetria a percorrere l'intervallo intero e
quindi ad avere i salti troppo piccoli. E' vero il contrario: e' il braccio con la
negation map che ha bisogno di `step_base + 1`, e con quello i due bracci pareggiano
(1,73 contro 1,72), meglio in 24 chiavi su 30.

**Why:** sostituisce [[negation-map-danneggia-k]]. La negation map non fa danno:
era misurata con salti sbagliati per lei. Ma non rende nemmeno il sqrt(2) che
dovrebbe — a taratura giusta pareggia e basta, quindi il #7 resta aperto
(vedi [[cicli-sterili-tre-difetti]]).

**How to apply:** in `main.cu` c'e' gia' la patch `LS_STEP_DELTA` (variabile
d'ambiente, riga ~617) che sposta `step_base` a runtime; `main.cu.bak.bloccoG` e' il
backup pre-patch. Prima di rendere permanente il +1: completare delta +2 (mancano
13 chiavi) e rifare la misura con la negation map accesa, che e' la configurazione
di default. Config: 393k canguri (8/thread, 131072 tame, 262144 wild), DP=8,
MAX_HOPS=65536. Dati in `/srv/condivisa/CAMPAGNA_7/dati/blocco_G.csv`.

## Reso permanente — v11.20, 3 settembre 2026

`step_base` ha un `+1` fisso in `main.cu` (blocco "Taratura dei salti", ~riga 616).
`LS_STEP_DELTA` sopravvive ma e' diventato un override **assoluto**, non additivo:
`LS_STEP_DELTA=0` riproduce la taratura pre-11.20 e i delta conservano lo stesso
significato che hanno in `blocco_G.csv`, quindi la campagna (delta +2 e +3) si
puo' finire senza ricompilare. Verificato sul binario: default 23 -> 24,
`=0` -> 23, `=2` -> 25; self-test 48 ALL PASS e chiave trovata.
Backup pre-modifica in `main.cu.bak.pre_11_20`.
