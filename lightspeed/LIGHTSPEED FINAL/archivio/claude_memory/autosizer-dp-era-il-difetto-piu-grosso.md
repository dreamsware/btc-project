---
name: autosizer-dp-era-il-difetto-piu-grosso
description: L'auto-sizer sceglieva DP=32 e una tabella hash da 3,5 GB — 6,5x di rallentamento sul puzzle 60, piu' grosso del #7 e del kernel messi insieme; corretto in v11.24
metadata:
  type: project
---

Scoperto il 4 settembre 2026 facendo girare il solver **come lo userebbe una
persona normale**, con la config di default. Tutte le misure precedenti erano su
config scritte a mano, dove il difetto non si vedeva.

## La misura di controllo (l'unica che conta)

Due binari identici tranne l'auto-sizer, entrambi con lo `step_base +1` della
11.20. Sei run sul puzzle #60, **a freddo** (50-53 C imposti prima di ogni run),
ordine A/B alternato fra le coppie:

```
bin        tempi (s)              mediana    K mediano   GH/s
pre-fix    209,2  201,1  196,0     201,1      36,49      0,173
v11.24      26,8   37,1   30,9      30,9      22,59      0,77-1,39
                                 -> 6,51x  (peggior caso 5,64x)
```

Tutte e sei hanno recuperato la chiave corretta `0xfc07a1825367bbe`.

## La catena causale

1. `HASH_CAPACITY` veniva auto-dimensionata **dalla VRAM libera**: 67.108.864
   voci, 3584 MB (main.cu, blocco AUTO-DETECT).
2. `calculate_optimal_dp_modulus` sceglieva il **piu' piccolo** DP che riempisse
   quella tabella al 40%. Tabella grande => DP minuscolo: **DP_MODULUS = 32**.
3. Un DP ogni 32 passi = un inserimento in hash + due lookup GLV ogni 32 passi,
   e quel percorso costa ~5,3x un hop. Throughput da 1,44 a **0,173 GH/s**.

Alla soluzione la tabella sta allo **0,07%**: i 3,5 GB che stava cercando di
"usare" non sono mai stati il vincolo.

## Il modello del codice e' smentito

`overhead = n_canguri x DP / sqrt(N)` prevede che K salga da 1,9 a 386 fra
DP=2^8 e DP=2^17 sul #60. Misurato su quello stesso intervallo: **K piatto a
7-9**. Il cap sul branco che poggiava su quel modello e' stato sostituito con un
cap misurato (`sqrt(N)/700`, pavimento 1e6).

**Why:** e' la stessa famiglia del kernel morto del #7 e della jmp2 che e' una
copia — il codice buono esiste e non gira, o gira un modello che nessuno ha mai
confrontato con la macchina. Qui in piu' il difetto era invisibile perche'
nessuno lanciava mai il solver col config di default.

**How to apply:** l'attribuzione fra le tre modifiche (politica DP invertita,
cap della tabella hash a 2^24, cap del branco) **non e' stabilita**: i singoli
passi cadono dentro la varianza run-a-run, che su questa macchina e' 2-3x sul K.
E' stabilito l'effetto combinato, 6,5x. Non citare i sotto-fattori come misurati.
Nota metodologica costata ore: il binario pre-fix e' stabilissimo (0,173-0,174
GH/s su tutta la campagna), quello corretto no — quindi i confronti fini vanno
fatti interlacciati e a freddo, mai in sequenza. Vedi
[[misura-K-non-riproducibile-fra-sessioni]] e [[cicli-sterili-tre-difetti]].

## Retest del #70 (4 set, stesso protocollo a freddo)

```
pre-fix    2401,4 s   TIMEOUT — NON risolve il #70 in 40 minuti
v11.24      939,1 s   CORRETTA, K=68,08
```
Il pre-fix sceglie **DP=2^10** su un range di 69 bit: la tabella si riempie,
il refresh all'85% scatta **21 volte** buttando i DP accumulati, e non arriva
mai in fondo. Il guadagno qui non e' quantificabile: e' la differenza fra
risolvere e non risolvere.

## Quello che NON e' chiuso

L'auto-sizer e' molto meglio ma non e' all'ottimo. Sul #70 la configurazione a
mano (branco 2,23M + DP 2^20) fa **371,5 s** contro i 939,1 s dell'automatico,
che sceglie DP=2^22 e lascia il branco a 8,25M. Restano ~2,5x sul tavolo.
Il cap del branco `sqrt(N)/700` non morde a 69 bit (darebbe 24,5M) e il DP
supera il bersaglio.

**How to apply (aggiornata):** la superficie e' a DUE dimensioni, branco x DP, e
i run singoli hanno varianza 2-3x sul K: non si taratura a colpi di run singoli
in sequenza — ci ho perso ore stanotte e una conclusione (l'allineamento ai
blocchi) era rumore. Serve una campagna interlacciata a freddo, un fattore alla
volta, ~1 ora per punto a 69 bit.

