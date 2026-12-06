---
name: puzzle-dataset-160
description: dataset verificato dei 160 puzzle in /srv/condivisa/PUZZLE_DATASET, costruito dalla transazione di finanziamento e non da liste di terzi
metadata:
  type: reference
---

`/srv/condivisa/PUZZLE_DATASET` — costruito il 30 agosto 2026, riproducibile con
gli script in `script/`.

Parte dalla transazione di finanziamento
`08389f34c98c606322740c0be6a7125d9860bb8d5cb182c02f98461e5fa6cd15`
(blocco 339085): 256 output, l'output N-1 e' il puzzle #N e vale N x 100.000
satoshi — verificato su tutti e 256, zero eccezioni. Le chiavi private vengono
da una fonte esterna ma entrano solo se superano quattro controlli (indirizzo
on-chain, intervallo 2^(n-1)..2^n, indirizzo derivato, pubkey derivata contro
quella esposta dalla catena): **83 verificate, zero scarti**.

    160 puzzle | 83 chiavi verificate | 88 spesi | 88 pubkey esposte
    88 firme (r,s) | 0 valori di r ripetuti

**Why:** una lista di chiavi trovata in rete non e' una prova, e su questo
lavoro un dato sbagliato costa giorni. Qui ogni riga e' verificabile da sola.

**How to apply:** e' la base per la domanda ancora aperta — se il creatore abbia
generato le chiavi con un processo che lascia una firma statistica. Prima
misura: le 83 chiavi normalizzate nel loro intervallo danno media 0,504 e
mediana 0,500 (attese 0,5), dev.std 0,269 contro 0,2887 — su 83 campioni non e'
significativo. I test veri (bit alti, distanze fra chiavi consecutive,
correlazione indice/valore, test di sequenza) NON sono ancora stati fatti.
La strada del nonce invece e' chiusa: [[nonce-road-closed-rfc6979]].
