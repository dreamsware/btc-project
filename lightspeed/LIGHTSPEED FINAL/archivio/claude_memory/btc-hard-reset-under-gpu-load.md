---
name: btc-hard-reset-under-gpu-load
description: btc si resetta a freddo senza lasciare log — 5 volte in 6 giorni; il 03/09 alle 02:50 e' successo a macchina COMPLETAMENTE FERMA: non e' il carico GPU
metadata:
  type: project
---

**Il titolo di questa nota e' superato: il carico non c'entra.** Tenuto il nome
per non rompere i link.

## I reset, tutti senza una riga di log

```
29/08 23:23:54   sotto carico (sar 23:10 -> 82% user)
29/08 23:26:57   3 minuti dopo il boot
30/08 22:18:12   sotto carico moderato (33% user), GPU a 334 W poco prima
03/09 01:05:56   sotto carico (Blocco G dalle 00:33)
03/09 02:50:11   A VUOTO — sar dice 94,75% idle nei 10 minuti precedenti
03/09 02:52:24   il journal si ferma 26 s dopo il desktop; poi macchina spenta
                 fino alle 22:22 del 03/09 (spegnimento manuale o sesto reset)
```

In nessuno dei casi c'e' panic, OOM, Xid nvidia, MCE, errore EDAC o shutdown
termico. Cercati su tutto il journal e su kern.log: **zero**.

## La prova che scagiona il carico

Alle 02:50 del 3 settembre non girava niente. Verificato due volte:
- `sar -f /var/log/sysstat/sa03`: finestra 02:40->02:50 = 3,85% user, **94,75% idle**
- i file toccati fra 01:42 e 02:50 sono solo i log di `npm` (01:45, 02:15, 02:45)
  e le pulizie di Claude Code. Nessun `lightspeed_core`, nessun Singular,
  nessuno `scan_lento.py`.

La sessione era ferma dalle 01:42. La macchina si e' resettata **da sola, a
riposo**, dopo ~100 minuti dall'ultimo lavoro pesante.

**Why:** se cade a ~70 W come a ~350 W, la variabile non e' il consumo istantaneo.
Restano: alimentatore in degrado (condensatori), rete elettrica (un buco di rete
spiega anche il riavvio automatico in 107 s: BIOS con "restore on AC power loss"),
VRM della scheda madre. Il contesto hardware pesa: **Celeron 2955U 1,4 GHz
(15 W, 2 core) su scheda ONDA AK2980** — una board da mining — che alimenta una
**RTX 3080 con power limit a 340 W** e 7,7 GB di RAM. Il rapporto fra la sezione
di potenza della board e la scheda video e' fuori scala.

**How to apply:** non cercare piu' la causa nel codice o nei log, e non dare per
scontato che basti alleggerire il carico GPU — a 02:50 il carico era zero.
Le mosse che cambiano qualcosa sono fisiche: abbassare il power limit della 3080
(`nvidia-smi -pl 200`, il minimo ammesso e' 100 W) per togliere stress
all'alimentatore, provare un gruppo di continuita' per escludere la rete,
e in ultimo sostituire l'alimentatore. Operativamente: salva su disco spesso,
mai tenere l'unica copia di un ragionamento dentro la sessione, e aggiorna
`/srv/condivisa/CHECKPOINT.md` dopo ogni passo che produce un dato.
Collegato a [[oom-kill-pinned-kangaroo-copy]] e
[[gpu-is-thermally-throttled-not-stalling]].
