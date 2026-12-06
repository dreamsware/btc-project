---
name: bacheca-web-per-jeff
description: La pagina web dove Jeff manda richieste e Claude esegue funziona, ma chiede l'accesso e lui non ce l'ha
metadata:
  type: project
---

Artifact: https://claude.ai/code/artifact/9c32f844-63c5-4c21-8f83-459042ae5ba1

Costruita il 06/09/2026: pagina pensata per telefono dove Jeff tocca un pulsante
o scrive una richiesta, la richiesta finisce in coda, Claude la esegue sulla
macchina e l'output compare sotto la sua domanda. Il giro completo e stato
provato e funziona. Ogni richiesta resta archiviata con autore, ora, testo,
stato e output.

**Il difetto che la rende inservibile allo scopo:** una pagina che dichiara la
capacita `db` resta interna all'organizzazione, quindi chiede l'accesso a chi la
apre. Jeff ha solo un telefono e nessun account, e si e fermato li. Willy non
vuole condividere il proprio account, giustamente.

Due errori miei da non ripetere se si rifa una pagina simile:
- `snap.data()` e un metodo, non una proprieta;
- l'oggetto che torna e di sola lettura, quindi non ci si puo aggiungere l'id:
  in strict mode solleva un'eccezione e fa saltare il disegno dell'elenco senza
  dire niente. Costruire un oggetto nuovo.

Alternative discusse: una pagina di **sola lettura** (senza `db`) si condivide
con un link che si apre senza accesso — Willy per ora ha detto di no; la posta
elettronica; la chat condivisa, scartata perche e una fotografia non viva e
mostrerebbe tutta la conversazione, compresi i lavori che Willy non vuole
mostrare.

Il controllo automatico che leggeva la coda ogni minuto e stato fermato.

Vedi [[trading-jeff-su-btc]].
