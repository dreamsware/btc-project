---
name: misura-K-non-riproducibile-fra-sessioni
description: RISOLTO — non era deriva della macchina ma una corsa fra script miei: le misure delle 03:53-04:10 girarono contro il binario con la negation map SPENTA
metadata:
  type: project
---

Scoperto il 1 settembre 2026, dopo che tre modifiche consecutive sembravano
peggiorare K e nessuna ne era responsabile.

    stesse 60 chiavi, stesso config (393.216 canguri, DP=8), stesso eseguibile:
      31/08 04:04   media 2,221   mediana 1,743
      31/08 23:xx   media 2,872   mediana 2,857     <- binario IDENTICO, file conservato
      differenza +0,651 +- 0,284

    ma due batch consecutivi nella stessa finestra:
      ripetizione A  2,870      ripetizione B  2,873
      differenza +0,003 +- 0,008   -> ripetibile allo 0,1%

**Why:** la misura e' precisa dentro una finestra e cambia del 29% fra finestre.
Quindi non e' rumore statistico ne' varianza del metodo: e' stato della macchina.
Scagionati con prova diretta: il codice (sorgenti ripristinati byte per byte), il
compilatore e il binario (rieseguito il file originale conservato, da' 2,872), il
config e lo script (mtime invariati), il seme dei salti (12345 fisso), lo stride
(= range_low/num_tame, deterministico), i parametri adattivi (non ce ne sono
legati al tempo). **Causa ancora ignota.**

**How to apply:** finche' non e' spiegata, **nessun confronto di K fra batch
separati nel tempo e' valido**. Regola operativa: i due bracci di ogni confronto
vanno eseguiti consecutivamente, nella stessa finestra, meglio se alternati.
Conseguenze sui risultati del 31/08:
  - VALIDI (tutti in finestra 03:26-04:10): rapporto tame:wild 1:1/1:2/1:3;
    dimensionamento DP (786k/dp4 vs 393k/dp8 vs 196k/dp16); primo A/B della
    negation map.
  - SOSPETTO: il secondo A/B della negation map, quello con "1,000x e IC95
    +-0,5%" — i due bracci sono delle 04:04 e delle 07:24. Vedi
    [[negation-map-inerte]], da riverificare.
  - VOID: tutti i confronti di v11.20/v11.21 contro la base delle 04:04. La
    v11.20 NON era peggiore: v11.20 (2,842), v11.21 (2,884) e v11.19 ripristinata
    (2,879) sono indistinguibili fra loro.
  - Da rivedere anche il valore assoluto di K nel confronto con RCKangaroo
    ([[rckangaroo-misurato-sulla-nostra-3080]]): il loro 1,477 e' stato misurato
    in finestra B, dove il nostro e' 2,87 e non 2,22.


**RISOLTO il 1 settembre 2026.** Non era stato della macchina: era una **corsa fra
script miei**. Lo script `ab_negmap.sh` costruiva il binario con la negation map
spenta, misurava, poi ripristinava i sorgenti e **ricompilava**; io avevo lanciato
lo sweep dei rapporti tame:wild in parallelo, mentre quella ricompilazione era
ancora in corso. Le misure prodotte fra le 03:53 e le 04:10 — fra cui
`K60_393k_dp8.csv` con K=2,221 — hanno quindi girato contro il **binario
sbagliato**, quello con la simmetria disattivata.

Prova: l'A/B intrecciato (bracci alternati sulla stessa chiave) da' negation map
spenta = 2,221, esattamente il valore "irriproducibile". Il 2,87 e' il valore
corretto della v11.19 con la simmetria accesa.

**How to apply — la regola resta, rafforzata:** mai lanciare una misura mentre una
compilazione e' in corso, e mai piu' di un lavoro GPU alla volta. E i due bracci
di un confronto vanno **intrecciati** (binari costruiti prima, poi alternati
chiave per chiave): e' l'unico schema che rende impossibile questo errore.
Vedi [[negation-map-danneggia-k]].
