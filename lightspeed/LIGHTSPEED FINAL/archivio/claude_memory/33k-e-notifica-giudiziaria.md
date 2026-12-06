---
name: 33k-e-notifica-giudiziaria
description: I 33k non sono reperti di Satoshi: sono i convenuti di una causa, notificati via OP_RETURN il 22/05/2026
metadata:
  type: project
---

**Che cos'e' la lista dei 33k, verificato dalla catena il 9/9/2026.**
Il 22 maggio 2026, in un giorno solo, **33.049 dei 33.584 indirizzi** sono stati
toccati da **91 transazioni** con ~400 uscite da 546 sat ciascuna. Ogni
transazione porta un OP_RETURN che dice:

    COURT-ORDERED LEGAL NOTICE: https://www.ilawconotices.com/153119-2026

E' una notifica giudiziaria recapitata via blockchain (causa 153119/2026, Corte
Suprema di NY, ABC Company et al v. John Does). Letta da me nella tx grezza
6e015e1ce131b09ea587a95263e5835083ab76fd60eb9da2842721817280cc35, non riferita
da altri. Tutti e 33.094 gli indirizzi 33k sono lunghi esattamente 34 caratteri:
la lista e' passata da una regex, non dalla catena.

Conseguenze che ribaltano le ipotesi precedenti:
- **la lista non e' un reperto storico**: e' l'elenco dei destinatari di un atto
  legale del 2026. Nessun filo unisce quegli indirizzi se non un fascicolo, ed
  e' il motivo per cui non c'era nessuna vulnerabilita' condivisa (sez. 16-17
  del CHECKPOINT). Il 92% nasce fra 2020 e 2025.
- **i 69 indirizzi-puzzle dentro la lista sono l'eccezione**: 0 su 69 hanno
  ricevuto la notifica, mentre praticamente tutto il resto si'. Ce li ha
  innestati qualcuno da una lista pubblica di puzzle. Sono 69 su 69 irrisolti,
  mai spesi, senza pubkey.
- 40 indirizzi della lista non sono mai esistiti sulla catena: hanno ricevuto un
  atto giudiziario senza aver mai avuto un satoshi.

**Il puzzle non e' di Satoshi**: il suo autore e' operativo nel 2017, 2019 e
2023 (l'autore ha ricaricato con legge esatta: 900.000 x n nel 2017, 9.000.000 x
n nel 2023), mentre di Satoshi non c'e' attivita' on-chain dopo il 2010. La voce
nasce da un solo post di forum del 28/12/2015. L'autore ha scritto lui stesso
nel 2017: "a crude measuring instrument of the cracking strength of the
community". L'atto del **2019** e' quello che ci riguarda: un prelievo da 1.000
sat che ha esposto le pubkey dei puzzle multipli di 5, creando il bersaglio su
cui lavora Lightspeed.

Materiale: `~/Scrivania/33k/SFIDE_NASCOSTE.md`, `indirizzi_interessanti.csv`
(152 indirizzi). Vedi [[file-unico-33k-dormant]] e
[[relazioni-33k-strada-chiusa]].
