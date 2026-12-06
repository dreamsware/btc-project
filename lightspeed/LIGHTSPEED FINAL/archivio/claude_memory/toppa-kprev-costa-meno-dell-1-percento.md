---
name: toppa-kprev-costa-meno-dell-1-percento
description: Misurato — la toppa kprev scatta sullo 0,396% dei passi (esattamente 1/jts) e rompe la fusione in meno dell'1% delle collisioni; la fuga sul punto fisso non scatta MAI. Il #7 non vale 1,3x.
metadata:
  type: project
---

Strumentazione del 4 settembre 2026 (flag `NEGMAP_COUNTERS`, contatori per
thread e un solo atomicAdd al writeback). Una corsa sul puzzle #60:

```
passi           27.892.624.198
toppa kprev        110.514.000   = 0,3962%
punto fisso                  0   = 0,000000%
```

## Due risultati, ed entrambi cambiano il piano

**1. La toppa scatta esattamente al tasso della coincidenza.** 1/jts con jts=256
vale 0,3906%; misurato 0,3962%. Non sta rilevando una patologia: scatta quando
l'indice di salto ripete per caso.

Cosa costa in fusione: due canguri che si incontrano divergono solo se
*esattamente uno* dei due ha `kprev == j`, cioe' `2p(1-p) = 0,778%`.
**Il 99,2% delle collisioni si fonde comunque.**

**2. La fuga sul punto fisso (`x_new == kx`, riga ~1807) non scatta MAI** —
zero volte su 27,9 miliardi di passi. E' codice morto. L'unica gestione dei cicli
nel kernel vivo e' la perturbazione `kprev`, che funziona come rompi-ciclo
casuale: e' per questo che togliendola i canguri restano intrappolati
([[negmap-fuga-deterministica-fallita]]).

## Conseguenza operativa

**Non costruire la macchina di RCKangaroo (KernelB/KernelC, MD_LEN, buffer
circolare) per il punto #7.** Comprerebbe al massimo l'1%, non l'1,3x stimato
dalla tassonomia di RetiredCoder. Mezza giornata di kernel per l'1%.

**Why:** la stima di 1,3x veniva da "mirror con simmetria K~1,3 contro 1,6 del
3 vie", non da una misura sul nostro codice. La misura dice un'altra cosa.

**How to apply:** il √2 che la simmetria non rende va cercato altrove, e
l'ipotesi ancora in piedi e' quella del **doppio ripiegamento**: `mid_key` gia'
dimezza l'intervallo (e' la simmetria), e la negation map lo ripiega una seconda
volta sullo stesso spazio — il secondo ripiegamento non ha piu' niente da
dimezzare. E' coerente con i due bracci che pareggiano dopo la taratura dei salti
([[blocco-g-salti-mal-tarati]]) e incoerente con la spiegazione "difetto di
fusione". Prossimo passo: verificare l'interazione mid_key x negation map, non
scrivere kernel. Vedi [[cicli-sterili-tre-difetti]], da considerare superata sul
punto 3.
