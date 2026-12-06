---
name: k-measurement-needs-random-keys
description: per misurare K servono chiavi bersaglio casuali, non solo semi diversi: col bersaglio fisso K sembra 0,83 invece di 2,61
metadata:
  type: feedback
---

Misurando K sul self-test a 48 bit ci siamo fatti ingannare due volte dallo
stesso meccanismo, un parametro tenuto fisso che credevamo mediato:

1. **seme fisso.** Tre "ripetizioni" davano 1,314 / 1,372 / 1,337 e sembravano
   una conferma. Erano lo stesso tiro di dado rifatto: `JUMP_TABLE_SEED=12345`
   e' scritto nel config. Su 10 semi diversi la media saliva a 2,75, e il 12345
   risultava il secondo piu' basso dei dieci.
2. **chiave fissa.** Con 10 semi diversi ma sempre `db22d0e56040`, la config
   786.432/DP=4 dava K medio 0,834 — sotto l'1,15 di SOTA, cioe' un risultato
   troppo bello. Su **12 chiavi casuali** nell'intervallo la media e' **2,614**
   (mediana 2,252, IC95 [1,60–3,63]). Quella chiave sta al 71,3% del suo
   intervallo ed e' favorevole.

**Why:** il costo del kangaroo dipende soprattutto da dove sta la chiave nel
range. Variare il seme dei salti campiona una sorgente di rumore secondaria, non
quella dominante, e produce intervalli di confidenza stretti attorno al valore
sbagliato — che e' il modo peggiore di sbagliarsi.

**How to apply:** un K si annuncia solo se misurato su bersagli casuali generati
al momento (script `prova_chiavi_casuali.sh` nella cartella del progetto: genera
k casuale nel range, ne deriva la pubkey con
`PUZZLE_DATASET/script/verifica_chiavi.py`, lancia il solver). Dodici chiavi
danno un IC95 largo circa +-1: per distinguere due configurazioni vicine ne
servono di piu'. E prima di credere a un K: calibrare il contapassi con un
bersaglio senza soluzione, dove misurato e nominale devono coincidere.
Vedi [[herd-size-was-the-K-bug]].
