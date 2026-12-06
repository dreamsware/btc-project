---
name: negmap-fuga-deterministica-fallita
description: Sostituire la toppa kprev con una fuga deterministica dal punto NON funziona — i canguri finiscono in cicli e il cammino non avanza; misurato il 4/09
metadata:
  type: project
---

Tentativo del 4 settembre 2026 sul punto #7. Idea: la toppa
`if (j == kprev_arr[k]) j = (j+1) & jts_mask;` rende il salto dipendente dalla
**storia** del canguro e rompe la fusione dei cammini. Nel codice esiste gia' una
fuga *deterministica dal punto* (kernel `template<int BATCH_K>`, riga ~610,
commentata "2-cycle escape (deterministic from x)") che non gira mai. Portata nel
kernel vivo dietro il flag `NEGMAP_DET_ESCAPE`.

**Cancello di correttezza superato** (self-test 48 ALL PASS, chiave giusta), poi
A/B interlacciato a freddo sul puzzle #60:

```
flag OFF (toppa kprev)      26,5 s   risolve
flag ON  (fuga determ.)    600,0 s   TIMEOUT, non risolve mai
```

**Perche', dai log — questa e' la parte che vale:**
```
flag ON   1,72 GH/s  (PIU' VELOCE per hop: il confronto kprev non c'e' piu')
          DP prodotti esattamente costanti, 20480 tame / 28672 wild,
          identici da r125 a r140, e hash fill fermo allo 0,02%
flag OFF  hash fill che sale 0,37% -> 0,63%, DP nuovi che arrivano
```

DP costanti + tabella piatta = **si stanno riemettendo gli stessi DP**: i canguri
sono intrappolati in cicli e il cammino non avanza. Va piu' veloce e non va da
nessuna parte.

**La causa:** la fuga portata dall'altro kernel rileva solo un **punto fisso**
(`x_new == kx`, periodo 1). Un ciclo sterile della negation map ha **periodo 2**
(x0 -> x1 -> x0) e non viene visto. La toppa `kprev`, per quanto rompa la
fusione, e' **l'unica cosa nel kernel vivo che spezza i cicli di periodo 2**:
non si puo' togliere e basta.

**Why:** smentisce l'ipotesi che il #7 si chiuda con una modifica corta. Il piano
in RICERCA_7 diceva "passo 1, ore": il passo 1 cosi' com'e' non basta.

**How to apply:** l'unica strada e' la macchina di RCKangaroo, niente di piu'
economico — buffer circolare delle ultime MD_LEN distanze accumulate,
rilevamento della ripetizione **solo agli scarti pari** (i cicli della negation
map hanno lunghezza pari), e fuga presa in un punto canonico del ciclo, cosi'
che due canguri che si incontrano li' fuggano allo stesso modo. Vedi
[[cicli-sterili-tre-difetti]]. Il flag resta a 0 nel sorgente con il risultato
scritto accanto: non ritentare la versione economica.

**Diagnostico gratis che vale la pena aggiungere:** se il conteggio dei DP per
round e' costante e il riempimento della tabella non sale, il branco sta
ciclando. Nessuno se ne accorgerebbe altrimenti — va piu' veloce.
