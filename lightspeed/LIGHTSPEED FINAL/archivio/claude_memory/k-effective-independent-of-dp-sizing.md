---
name: k-effective-independent-of-dp-sizing
description: RETTIFICATA — il K astronomico non era ne' lo store dei DP ne' il cammino: erano 19,3 milioni di canguri su un intervallo la cui radice ne vuole molti meno
metadata:
  type: project
---

**Questa nota era sbagliata nella conclusione ed e' stata rettificata il 31
agosto 2026.** La lascio perche' l'osservazione di partenza resta valida e
perche' l'errore e' istruttivo.

Osservazione corretta: con l'audit riparato in v11.19, il self-test a 48 bit
dava K = 4296 con la tabella hash satura al 100% (DP=1024) e K = 4240 con la
tabella allo 0,31% (DP=2^20). Stesso K a due regimi di riempimento opposti,
quindi **il collo di bottiglia non era il dimensionamento DP**. Fin qui giusto.

Conclusione sbagliata: da li' avevo dedotto "allora e' il cammino —
inizializzazione dei wild, tabella dei salti, GLV". Non lo era.

**La causa vera:** entrambe le run avevano lo stesso branco, 19.281.408
canguri, mentre sqrt(N) dell'intervallo a 47 bit vale 11.863.000. **Piu'
canguri che radice di N**: il metodo vuole che il branco percorra in tutto
sqrt(N) passi, quindi sarebbero 0,6 passi a testa e tutto il resto e' spreco.
Variare il DP non poteva cambiare niente perche' il parametro sbagliato era
l'altro, ed era fisso in entrambe.

Vedi [[herd-size-was-the-K-bug]] per la misura e la correzione.
