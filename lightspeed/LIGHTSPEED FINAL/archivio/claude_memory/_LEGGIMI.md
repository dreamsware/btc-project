# claude_memory — COPIA DI RIFERIMENTO

Questa cartella è la **copia buona** della memoria di progetto di Claude Code su Lightspeed.

Decisione di Willy, 29/08/2026: la copia autorevole è questa, sulla condivisa. Va tenuta
aggiornata e arricchita fino a sostituire completamente quella locale.

## Perché esiste una copia locale

L'harness di Claude Code carica la memoria **solo** da
`~/.claude/projects/<progetto>/memory/` sulla macchina locale: non si può puntare a un
percorso di rete. Quindi il funzionamento è a **specchio**:

- si scrive nella cartella locale (è da lì che viene caricata all'avvio della sessione)
- si rispecchia **subito** qui, a ogni modifica

Questa cartella è il **riferimento di record**: è ciò che legge il box GPU, ed è ciò che
sopravvive se il profilo della macchina Windows si perde. La copia locale è un meccanismo di
caricamento, non la fonte di verità.

## Come usarla dal box GPU

Non c'è import automatico. All'inizio della sessione:

```
leggi claude_memory/MEMORY.md e i file che ti servono
```

`MEMORY.md` è l'indice: una riga per voce, con il gancio per capire quali aprire.

Oppure importarla nella memoria locale del box:

```bash
mkdir -p ~/.claude/projects/<nome-progetto>/memory/
cp "/srv/condivisa/LS_v.11.8 multigpu/claude_memory/"*.md \
   ~/.claude/projects/<nome-progetto>/memory/
```

⚠️ **Se entrambe le macchine ci scrivono, divergono** — esattamente come è successo al codice,
dove la copia Desktop è rimasta indietro di tre file dopo le modifiche fatte sul box. Meglio
che a scrivere sia una sola macchina e l'altra legga.

## Convenzione dei file

Un file = un fatto. Frontmatter con `name`, `description`, `metadata.type`:

- `user` — chi è l'utente, ruolo, preferenze
- `feedback` — istruzioni su come lavorare, con il perché
- `project` — lavoro in corso, obiettivi, vincoli non deducibili dal codice
- `reference` — puntatori a risorse esterne

I collegamenti fra file si scrivono `[[nome-del-file-senza-estensione]]`.

## Cosa NON va qui

Quello che il repository già racconta da solo: struttura del codice, fix passati, cronologia
git, contenuto di CLAUDE.md. La memoria serve per ciò che **non** è ricavabile leggendo i file
— decisioni, vincoli, misurazioni, cose provate e smentite.
