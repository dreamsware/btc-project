---
name: tabella-salti-non-conta
description: il seme della tabella dei salti pesa il 9% della varianza fra chiavi, e 512 voci non battono 256 — la tabella non e' un fattore confondente
metadata:
  type: project
---

Misurato il 1 settembre 2026 (campagna blocco AB, 800 misure, 10 semi x 2
dimensioni x 40 chiavi, self-test 48 bit, 393.216 canguri, DP=8):

    dispersione FRA semi (medie per seme):        0,207
    dispersione DENTRO un seme (fra chiavi):      2,250
    -> il seme conta il 9% di quanto conta la chiave

    256 voci contro 512:
      simmetria accesa  3,148 vs 3,155   t = -0,05   indistinguibili
      simmetria spenta  2,464 vs 2,546   t = -0,49   indistinguibili

**Why:** il timore era che tutte le misure precedenti, fatte con
JUMP_TABLE_SEED=12345 e 256 voci, misurassero *quella* tabella invece del
metodo. Misurato: non e' cosi'. E le 512 voci che usa RCKangaroo (JMP_CNT=512)
non ci danno nulla, quindi non e' li' il loro vantaggio.

**How to apply:** non serve variare il seme della tabella nei confronti futuri —
basta variare le chiavi bersaglio, che e' la sorgente di varianza dominante
([[k-measurement-needs-random-keys]]). E non serve passare a 512 voci: costa
16 KB di shared in piu' per niente.
