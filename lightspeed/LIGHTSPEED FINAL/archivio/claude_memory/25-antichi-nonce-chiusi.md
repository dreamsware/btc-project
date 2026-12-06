---
name: 25-antichi-nonce-chiusi
description: I 25 indirizzi antichi con pubkey esposta sono puliti: 864 firme, zero riusi di r, zero nonce deboli
metadata:
  type: project
---

Test eseguito il 9/9/2026 sui 25 indirizzi nati prima del 2014 che hanno la
pubkey esposta (71.495 BTC; elenco in `~/Scrivania/33k/227_antichi.csv`, firme
in `firme_25antichi.json`, script `test_nonce_25.py`).

**864 firme estratte** — tutte quelle che esistono sulla catena per quelle chiavi.

- riuso di r, dentro e FRA indirizzi (bug Android SecureRandom): **0 su 864**
- nonce piccolo k < 2^20 (tabella x(kG)): **0**
- k = z, -z, r, s, 1, 2, 2z, z+1: **0 su 6.912 combinazioni**, verificate
  ricavando d = (s*k - z)/r e ricalcolando d*G contro la pubkey vera
- batteria dei 52 test su tutti e 25 (668 s): **0 chiavi**; unica segnalazione
  LOW_S su 16 indirizzi su 25, che per firme anteriori al 2016 e' la norma
  (BIP62 e' diventato policy dopo), non una debolezza.

**Trappola statistica risolta**: le firme con r >= 2^255 sono il 40,4% invece
del 50% atteso, che sarebbero 5,6 sigma. Non e' un'anomalia: e' una miscela. I
due indirizzi che hanno speso nel luglio 2025 danno **0 su 144** (grinding di
Bitcoin Core >= 0.17), i vecchi stanno tutti sul 50%. Spezzare per indirizzo
prima di gridare all'anomalia.

Resta non provato un solo test di questa famiglia: **nonce k < 2^40 cercato col
kangaroo di Lightspeed puntato sul punto R** invece che sulla chiave (864
ricerche da pochi secondi l'una sulla 3080). E' l'unico modo di estendere il
test #19 oltre 2^20; il motore non e' mai stato collegato al nonce.

Nota che vale per tutti e 227: pubkey esposta NON vuol dire attaccabile. Sui
puzzle la chiave sta in un intervallo noto, qui nello spazio intero a 256 bit:
2^128 operazioni col kangaroo, cioe' fuori portata. Vedi
[[33k-e-notifica-giudiziaria]] e [[file-unico-33k-dormant]].
