---
name: trading-jeff-su-btc
description: Il progetto di trading di Jeff gira sulla macchina btc in ~/Scrivania/trading-jeff, con i vincoli hardware che ne condizionano l'architettura
metadata:
  type: project
---

Dal 06/09/2026 la macchina btc (dreamsware-btc8A) lavora al progetto di trading
Alpaca di Jeff Groover. Gli altri progetti sono sospesi: l'analisi 33k la porta
a termine l'altra istanza (Visual), Lightspeed e fermo.

Il progetto sta in `~/Scrivania/trading-jeff/` (NON in `~/trading_bot` come scrive
Jeff nei messaggi): venv Python 3.12.3, alpaca-py 0.44.0, pandas 3.0.5, numpy,
polars, pyarrow, scipy, matplotlib, pyyaml, python-dotenv. `.env` a 600 con le
chiavi paper, `.env.example` versionabile, `test_connection.py` gia collaudato
contro l'API (raggiunge Alpaca e gestisce il 401 in modo pulito), mancano solo
le chiavi vere.

I tre vincoli che decidono l'architettura, tutti misurati:
- CPU Celeron 2955U, 2 core a 1,4 GHz, **senza AVX/AVX2/FMA**: polars standard
  avvisa che crashera, serve la build `polars[rtcompat]`; PyTorch ufficiale
  rischia `Illegal instruction`, da provare col wheel CPU-only da 200 MB prima
  di scaricare i 3 GB della versione CUDA.
- RAM 7,7 GB: niente "500 titoli x 10 anni in pandas", si va a streaming di un
  simbolo per volta.
- GPU 1x RTX 3080 da 10 GB (non le 2x3090 che il progetto di Jeff assumeva).

Architettura concordata con Jeff: GPU solo per ricerca (feature calc, backtest,
parameter sweep, Monte Carlo), esecuzione live **senza GPU** e in processo
separato, CPU solo a orchestrare e parlare col broker. Per la parte GPU si parte
da CuPy (~100 MB) e non da torch, che arrivera solo col passo ML.

Due numeri da non dimenticare: un simbolo con 10 anni di barre a 5 minuti sono
~196k righe, 2-5 MB in parquet compresso, quindi 500 simboli stanno in 1-2,5 GB;
e in VRAM le curve di equity per combinazione esplodono (1M combo x 196k barre =
785 GB), quindi si riduce a scalari sulla GPU e si ricostruiscono le curve solo
per le prime N.

Stato completo e sempre aggiornato in `~/Scrivania/trading-jeff/STATO.md`:
leggilo per primo quando si riprende il progetto.

Al 06/09/2026 sono fatti gli obiettivi 1 (ambiente), 2 (script di connessione,
collaudato, mancano solo le chiavi) e 4 (CuPy, verificato numericamente a sei
cifre). Il downloader `download_bars.py` e scritto e passa il self-test, ma non
puo girare senza chiavi. Tutto e bloccato su quelle.

Il prossimo passo utile che non dipende da nessuno e il **benchmark GPU contro
CPU**: quante combinazioni di parametri al secondo regge la 3080. E il numero che
dimensiona il parameter sweep, e Jeff lo vorra comunque.

**12/09/2026 — revisione completa.** 38 rilievi esaminati con verifica
avversariale, 29 confermati, tutti corretti; self-test da 109 a 277 verifiche.
I tre critici: i dividendi erano dentro il prezzo (scaricato con `adjustment:
split`, ora `all` — su HYG erano 4,6% l'anno, e il motore certificava lo scoperto
come profittevole quando in realta' quei dividendi si pagano); una seduta di borsa
intera mancante invisibile perche' l'audit ricavava i giorni attesi dai giorni
presenti; e l'annualizzazione che ricadeva in silenzio su una costante sbagliata
(Sharpe 5,82 invece di 0,66).

Il difetto piu' insidioso era in `walkforward.py`: il riscaldamento delle medie si
mangiava 250 delle 502 sedute fuori campione mentre il confronto col compra-e-tieni
era misurato su tutte e 502 — strategia e metro su finestre diverse.

**Conclusione finale, su dati puliti:** la famiglia delle medie mobili incrociate non
ha vantaggio su questi 20 ETF. Sharpe mediano fuori campione +0,632, uno solo su
venti batte il compra-e-tieni (e solo perdendo meno), correlazione fra le due meta'
-0,029, e il valore-p del miglior risultato contro 500 permutazioni e' **0,253**: un
caso su quattro il caso da solo arriva altrettanto in alto.

Esito finale della ricerca in [[ricerca-trasversale-etf-chiusa]].

Vedi [[disco-btc-pieno-di-nvidia]] e [[bacheca-web-per-jeff]].
