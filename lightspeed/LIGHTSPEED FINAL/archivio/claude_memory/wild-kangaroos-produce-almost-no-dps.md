---
name: wild-kangaroos-produce-almost-no-dps
description: "RITRATTATO: i wild non sono rotti. Il loro deficit di DP e' l'uscita anticipata su collisione — i blocchi tame hanno gli indici bassi, girano per primi, e appena i wild entrano la chiave viene trovata e tutti gli altri blocchi escono al passo 0"
metadata:
  type: project
---

**Questa scheda ha contenuto per mezza giornata una diagnosi SBAGLIATA** (30/08/2026). La correzione
e' importante quanto il fatto, perche' l'errore era plausibile e ben supportato dai numeri.

## Cosa sembrava

`[DP_GEN]` mostrava i wild a 42.923-108.177 DP contro i 102.834.176 attesi, mentre i tame
centravano la previsione. Sembrava un difetto grave del solver: senza flusso wild non ci sono
collisioni cross-type, quindi niente kangaroo.

## Cosa e' davvero

`[DIAG_WALK]` per finestra (v11.17) mostra che **non e' un fenomeno statistico ma un confine di
indice**: cammina solo la prima finestra di wild, quelle successive zero.

```
WILD w0  indici  6427136..6427391   camminati 256/256 (100.0%)
WILD w1  indici  8033920..8034175   camminati   0/256 (  0.0%)
...tutte le altre 0%
```

Nel kernel, in cima al loop dei passi: `if (*d_collision_found) goto writeback_rc;`.
I tame occupano gli indici **bassi**, quindi i loro blocchi partono per primi e completano il round.
Quando parte il primo blocco wild la tabella tame e' gia' piena, la collisione scatta subito, il
flag si alza e **tutti i blocchi wild successivi escono al passo 0 senza camminare**.

**La prova che esclude il difetto:** su un round a DP radi i tame fanno 47.936 DP contro 50.212
attesi, cioe' il **95,5%** di un round COMPLETO. Se il round fosse stato troncato sarebbero corti
anche loro. I 14 DP wild corrispondono a circa un blocco e mezzo: esattamente chi ha fatto in tempo
a partire.

Il solver si comporta correttamente. Il self-test trova la chiave appena i wild entrano in campo.

## Il difetto VERO emerso dal ritrattare

`main.cu:2153` conta gli hop cosi:

```c
hops_this_round += (double)gpus[g].kangaroos * (double)config.max_hops;
```

E' un'**assunzione**, non una misura: ogni blocco uscito in anticipo viene contato come se avesse
camminato per intero. Vedi [[total-hops-is-a-host-side-fiction]].

**How to apply:** prima di dichiarare rotto un sotto-sistema sulla base di un conteggio per round,
verificare che il round sia arrivato in fondo. Il segnale affidabile e' se la controparte SANA e'
al 100% della sua attesa: se lo e', il round e' completo e il deficit e' reale; se non lo e',
si sta misurando un round troncato. Vedi [[selftest-48-does-not-exercise-dp-sizing]].
