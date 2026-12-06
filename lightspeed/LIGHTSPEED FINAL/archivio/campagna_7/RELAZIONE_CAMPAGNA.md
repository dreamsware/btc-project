# Campagna sul punto 7 — relazione

1-2 settembre 2026. Dati grezzi in `dati/`, script in questa cartella, log in `log/`.
Tutte le misure su RTX 3080, self-test a 48 bit, chiavi bersaglio casuali generate
al momento e verificate.

---

## 1. Dove siamo, in una tabella

Tempo di soluzione proporzionale a K / throughput, tutto misurato sulla **stessa
scheda**:

| | K | GH/s | tempo relativo | vs RCKangaroo |
|---|---|---|---|---|
| noi, configurazione attuale | 3,152 | 1,30 | 2,425 | **3,9x piu' lenti** |
| noi, con una `#define` | 2,505 | 1,30 | 1,927 | **3,1x piu' lenti** |
| RCKangaroo v3.1 (CUDA) | 1,477 | 2,37 | 0,623 | — |

Il divario residuo si scompone in **1,70x su K** e **1,82x sul throughput**
(istruzioni eseguite per hop, non occupancy).

Per riferimento storico: il 30 agosto K era **4296**.

---

## 2. Il risultato principale

**La negation map peggiora K del 27%.** Spegnerla e' un guadagno immediato di
**1,27x** e costa una riga: `#define DISABLE_NEGMAP_AB_TEST 1`
(`kernels/kangaroo_kernels.cu:57`).

    800 coppie intrecciate, 10 semi della tabella dei salti x 2 dimensioni x 40 chiavi
    K simmetria ACCESA  3,152   (mediana 2,949)
    K simmetria SPENTA  2,505   (mediana 1,965)
    differenza appaiata -0,647 +- 0,104    t = -6,20
    guadagno 0,786x    IC95 [0,736 - 0,840]

**Tutte e 20 le combinazioni seme x dimensione mostrano la penalita'**, da 0,676x
a 0,877x. Nessuna eccezione.

---

## 3. Cosa e' stato escluso, e con quale prova

| ipotesi | verdetto | prova |
|---|---|---|
| cicli sterili | **max 7,7%** | togliere del tutto la fuga dal 2-ciclo costa il 7,7% (t=+2,74); *dove* si fugge non conta (j+1 contro j+meta' tabella: t=-0,44) |
| collisioni scartate | **zero** | i contatori `useless(mirror)` e `false positives` restano a 0 su 180 run |
| tipo di collisione | **nessun effetto** | K identico per TAME-WILD+, TAME-WILD-, con e senza `inv_xor` |
| tabella dei salti | **9% della varianza** | 10 semi; la dispersione fra semi e' 0,207 contro 2,250 fra chiavi |
| 512 voci (come RCKangaroo) | **nessun guadagno** | 3,148 vs 3,155 con simmetria; 2,464 vs 2,546 senza |
| rapporto tame:wild | **nessun effetto** | 2:1, 1:1, 1:2, 1:3 danno 3,246 / 3,267 / 3,243 / 3,240 — tutti entro 0,03 |

Il 27% della simmetria **non viene dai cicli** — che e' il tema di tutta la Parte 2
della ricerca di RetiredCoder — e **non viene dalle collisioni perse**. Ogni run
trova esattamente una collisione e risolve. La simmetria non produce collisioni
peggiori: **le fa arrivare piu' tardi**.

---

## 4. La crisi di metodo, e come si e' risolta

Per due ore le misure sono sembrate irriproducibili: lo stesso binario sulle stesse
chiavi dava K=2,221 e K=2,872 a venti ore di distanza, pur essendo ripetibile allo
0,1% dentro la stessa finestra.

**Causa: `mv` conserva la data di modifica del file.** Gli script che ripristinavano
un sorgente con `mv` lo rendevano piu' vecchio dell'oggetto gia' compilato; `make`
decideva che non c'era nulla da fare e **lasciava in piedi il binario precedente**.
Le misure delle 03:53-04:10 del 31/08 hanno cosi' girato contro il binario con la
simmetria spenta senza che nessuno lo sapesse — ed e' esattamente per questo che
davano 2,221.

Il ripristino fatto con `cp` (che aggiorna la data) funzionava, il che ha reso il
depistaggio piu' convincente.

**Regole adottate, e sono la parte piu' importante di questa campagna:**

1. i due bracci di un confronto vanno **intrecciati** — binari costruiti prima,
   usati per nome, alternati chiave per chiave;
2. **mai** usare `lightspeed_core` in un esperimento: solo binari con nome esplicito;
3. **un solo lavoro GPU alla volta**; mai una misura mentre una compilazione gira;
4. una riga scritta su disco per ogni misura, cosi' un reset non fa perdere nulla;
5. le patch al kernel vanno applicate **dentro l'intervallo di righe del kernel
   vivo**: le stesse righe esistono anche in `kernelA_local`, che non parte mai.

---

## 5. Il meccanismo del 27%: ipotesi in piedi e ipotesi caduta

**Caduta.** Avevo proposto che sotto la negation map wild+ e wild- collassino in una
famiglia sola (lo dice il commento in `main.cu:2434`), facendoci ricadere dal metodo
a 3 vie (K~1,6) al classico (K~2,1), rapporto 1,31 contro il 1,27 misurato. La
previsione verificabile era che con la simmetria accesa l'ottimo del rapporto
tame:wild si spostasse verso 1:1. **Il blocco F l'ha smentita:** il rapporto non
conta affatto.

**In piedi.** Il codice ripiega lo spazio **due volte**. Il trucco del `mid_key`
(`[SYMMETRY] half_range = 46 bits`) *e' gia'* lo sfruttamento della simmetria; la
negation map ne applica un secondo allo stesso spazio. Se il doppio ripiegamento
manda i canguri fuori dall'intervallo previsto, la corrispondenza si rompe. Da
verificare nel blocco G.

---

## 6. Prossimi passi, in ordine di valore

1. **Spegnere la negation map** — 1,27x, misurato, una riga. Da fare subito.
2. **Blocco G**: verificare il doppio ripiegamento. Se e' quello, si recupera la
   simmetria *e* il suo beneficio.
3. **SOTA v2 a due branchi** — e' il metodo che RetiredCoder usa con la simmetria,
   K=1,15. Dal nostro 2,505 sarebbero 2,2x.
4. **Il kernel**: 3.326 istruzioni-thread per hop contro le loro 2.042 (1,63x).
   Escluse gia' vettorizzazione (nvcc la fa da solo), `__noinline__` (le funzioni
   marcate non sono quelle del kernel vivo), geometria (la loro peggiora da noi) e
   occupancy (usano il nostro identico 33%).
