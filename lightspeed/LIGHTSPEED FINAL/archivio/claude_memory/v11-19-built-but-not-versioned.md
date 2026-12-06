---
name: v11-19-built-but-not-versioned
description: v11.19 chiusa il 30/08: version.h bumpato, le due bugie del pannello corrette, self-test superato
metadata:
  type: project
---

CHIUSA il 30 agosto 2026 alle 23:15. Stato precedente, per memoria — alle 22:14: `main.cu` contiene il fix v11.19 (audit della
tabella hash catturato PRIMA del refresh che la svuota — marcatori v11.19 alle
righe 1206, 1726, 2127) ed e' **gia' compilato** in `lightspeed_core`
(verificato con `strings`: c'e' "tabella davvero vuota PRIMA del refresh", non
c'e' piu' "nothing to audit this round"). Ma `include/version.h` e' rimasto a
**11.18** e nessuna run e' stata fatta dopo il link.

**Why:** un binario che dichiara una versione diversa dal codice che contiene
rende indistinguibili due log che si contraddicono — e' esattamente cio' che
[[bump-version-every-update]] esiste per impedire. La v11.19 finora e' solo
codice compilato, non un risultato.

**How to apply:** prima di lanciare qualunque run, portare version.h a 11.19 con
la voce di changelog nello stesso edit, e includere nella stessa versione le due
correzioni ancora aperte, che sono la coda dello stesso errore (il nominale
rientrato dalla finestra dopo [[total-hops-is-a-host-side-fiction]]):
  - `src/info_performance.cpp:249-255` — il pannello ricalcola speed_hist come
    config.kangaroos * max_hops * rounds e ignora avg_hops_per_sec gia' corretto
    che main.cu gli passa (per questo diceva 4,357 GH/s contro 1,515 di [R1]);
  - `main.cu:2299` — gpu_hops nel pannello e' ancora nominale.
Test di accettazione: la riga [R1] e il pannello devono dare lo stesso numero.


**Chiusura (30/08, 23:15).** version.h -> 11.19 con changelog; corrette
`src/info_performance.cpp` (speed_hist ora usa total_hops misurato) e
`main.cu` (gpu_hops per-GPU misurato, con contatore DP separato per scheda).
Build exit 0, self-test 48 bit superato: chiave `db22d0e56040` corretta, e la
riga [R1] e il pannello stampano lo stesso numero (0,273 GH/s e 50.964.689.920
hop in entrambi). Backup pre-modifica: `*.bak.pre1119` nella cartella del
progetto.
