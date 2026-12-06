---
name: nonce-road-closed-rfc6979
description: la strada del nonce sui puzzle e' chiusa con dimostrazione: tutti e 15 i nonce ricostruiti della transazione del creatore sono esattamente RFC6979
metadata:
  type: project
---

Il 30 agosto 2026 abbiamo ricostruito i nonce della transazione
`17e4e323cfbc68d7f0071cad09364e8193eedf8fefbcbd8a21b4b65717a4b3d3`
(1 giugno 2019, 21 input, 1 output), quella con cui il creatore dei puzzle ha
speso da #65, #70, #75 ... #160 esponendone le chiavi pubbliche.

Di quei 20 input puzzle, 15 sono poi stati risolti: chiave privata pubblica e
verificata. Da `s = k^-1 (h + r d)` si ricava `k = (h + r d) s^-1`, quindi il
nonce e' calcolabile. Ognuno verificato ricalcolando k*G e controllando x ≡ r.

    nonce identici a RFC6979                           5 / 15
    identici a RFC6979 a meno del segno (low-s BIP62) 10 / 15
    spiegati                                          15 / 15

**Why:** i dieci "diversi" non lo erano. Con la normalizzazione low-s il nonce
ricavato e' l'opposto di quello vero, e il controllo x ≡ r passa lo stesso
perche' k*G e -k*G hanno la stessa ascissa. Chi non tiene conto di questo
conclude "5 su 15" e crede di aver trovato un'anomalia dove non c'e'.

**How to apply:** non riaprire la strada del nonce sui puzzle. Il creatore ha
firmato con un wallet deterministico standard: niente RNG debole, niente bias,
niente riuso (zero r ripetuti su 184 firme raccolte). Per #140/145/150/155/160
il nonce e' HMAC-SHA256(d, h), cioe' dipende dalla chiave che si cerca:
circolare. Dati e metodo in /srv/condivisa/PUZZLE_DATASET (vedi RELAZIONE.md).
Resta aperta l'altra domanda, la struttura del generatore delle chiavi:
[[puzzle-dataset-160]].
