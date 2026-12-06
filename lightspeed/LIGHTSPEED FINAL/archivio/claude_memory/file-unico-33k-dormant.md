---
name: file-unico-33k-dormant
description: 33.094 indirizzi del 33k + 500 top dormant in un solo file completo, con date, saldo, pubkey e impronta del wallet
metadata:
  type: project
---

`~/Scrivania/33k/33k_dormant_completo.csv` (11,8 MB) e `.xml` (36,5 MB): 33.584
indirizzi unici in un unico file (33.084 solo 33k, 490 solo dormant, 10 in
entrambi), prodotti da `~/Scrivania/33k/estrai_completo.py` l'8/9/2026.
Colonne: indirizzo, fonte, tipo, tecnologia, pubkey, data creazione conto,
saldo, prima/ultima ricezione, primo/ultimo invio, software del wallet.

I dati vengono dai server Fulcrum in batch da 100 (600-800 indirizzi/s), non
dalle API HTTP che ci avevano bannati; le date dai timestamp dei blocchi
(30.033 altezze in cache locale). Solo i 384 indirizzi che hanno speso hanno
una pubkey sulla catena: e' un fatto della blockchain, non un buco dei dati.
Stessa cosa per la colonna del software: il programma non e' registrato, si
deduce dalla transazione di spesa (pubkey compressa, version, locktime,
sequence, low-s, grinding di r, BIP69) e senza spesa la colonna lo dichiara.

Restano 40 indirizzi senza date: non sono un errore, non sono mai apparsi
sulla catena (verificato due volte, richiesta singola + scansione di settembre).

Lo script e' riprendibile (stato_estrazione.json, cache_blocchi.json,
cache_tx.json) e con `--solo-scrittura` rigenera i file senza toccare la rete.
Vedi [[btcsave-referti-puliti-per-costruzione]].
