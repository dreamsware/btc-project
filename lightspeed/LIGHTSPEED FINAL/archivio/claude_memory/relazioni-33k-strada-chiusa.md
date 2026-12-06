---
name: relazioni-33k-strada-chiusa
description: "Stesso momento" e "stesso software" non collegano gli indirizzi: misurato contro i 18 gruppi provati, lift 1,09x e 1,59x
metadata:
  type: project
---

Ipotesi di Willy (8/9/2026): se un indirizzo con pubkey e uno senza sono nati
nello stesso momento o dallo stesso software, c'e' una relazione. **Misurata
contro la verita' di riferimento (18 gruppi, 294 indirizzi provati per input in
comune) e respinta**, con i numeri in `~/Scrivania/33k/RELAZIONI.md`:

- **stesso software**: non e' definito per 33.200 indirizzi su 33.584 (senza
  firma non c'e' impronta). Dove si misura: lift 1,09x = zero. L'impronta del
  finanziatore, calcolabile per tutti, collega il 44,41% di TUTTE le coppie.
- **stesso momento**: non scende sotto il blocco (861 ts = 861 altezze). Sembra
  precisione 45%, ma 77% dei veri positivi vengono da UN proprietario, e quel
  caso e' circolare (la tx di "creazione" e' lo spruzzo di polvere, il gruppo
  nasce dallo spazzamento 3 blocchi dopo). Tolto: lift 1,59x, e "stessa tx"
  scende sotto il caso (p=0,978 su 2.000 permutazioni).
- le 79 coppie pubkey x senza-pubkey di un primo giro sono **ritirate**: 0 veri
  positivi provati, 4 falsi su 4 giudicabili. Ragione logica: la regola vale
  quando TUTTI i nostri indirizzi della tx hanno speso, il bersaglio richiede
  che almeno uno non abbia speso. Condizioni che si escludono.

Quello che invece regge: **1.023 gruppi / 6.392 indirizzi (19%) con lo stesso
FINANZIATORE**, provato dalla chiave che firma le tx di creazione (4.849 chiavi
firmanti, 1.033 ne firmano piu' d'una); 13 gruppi sono misti pubkey/senza. Prova
chi ha pagato, NON chi possiede (lift 0,52x sulla proprieta'). Piu' la catena
del resto: 1.095 componenti, 16.680 indirizzi, lift 1,73x.

Una sola relazione CERTA in tutto l'insieme: 1F3Cpgben5uRAMptnPRL9coAbKp9YmWqfb
= bc1qn878vf8699p32y3ehq2wwaq876uu7yye5m5ahc, stesso hash160
99fc7624fa2943151239b814e77407f6b9cf1099 (verificato a mano).

Rettifica al CHECKPOINT: la polvere e' 547 sat esatti per il 78,38% (non 93,8%)
e 548 sat per il 14,33%; insieme 92,71%.
Vedi [[file-unico-33k-dormant]] e [[btcsave-referti-puliti-per-costruzione]].
