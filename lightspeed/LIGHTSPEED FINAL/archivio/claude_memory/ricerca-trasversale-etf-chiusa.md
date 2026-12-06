---
name: ricerca-trasversale-etf-chiusa
description: Sei famiglie di strategie e 222.000 combinazioni sui 20 ETF di Jeff: nessun vantaggio sopravvive al nullo giusto
metadata:
  type: project
---

15-16/09/2026. Provate tutte le famiglie che mettono i venti ETF in relazione fra
loro — momentum trasversale, doppio momentum, ritorno alla media, filtro di
regime, parita' di rischio — piu' gli incroci di medie gia' fatti. **Sei famiglie,
222.208 combinazioni, ~28.000 estrazioni di nullo, zero sopravvissuti.**

Servi' costruire `croce.py` (motore trasversale, kernel CUDA, 94/94 controlli):
`backtest_gpu.valuta` valuta un titolo per volta e non puo' esprimere "scegli fra
i venti".

**La lezione di metodo, quella da riusare:** per una strategia che SCEGLIE il nullo
giusto non e' rimescolare i prezzi, e' la **scelta casuale** — K titoli a sorte
agli stessi ribilanciamenti, stessi costi. E il riferimento e' l'equipesato
ribilanciato allo stesso modo, non SPY: battere SPY in un quinquennio favorevole
non dimostra niente. Il costo va pagato sul turnover, non a forfait.

**Tre risultati che valgono piu' del verdetto:**
- Il momentum batte il caso sul RENDIMENTO (p=0,0014) ma non sullo SHARPE
  (p=0,189): volatilita' 19,05% contro 11,65% del tiro di dadi mediano. Alza
  numeratore e denominatore in proporzione uguale — e' concentrazione, non abilita'.
- Il filtro di regime ha la **mediana del nullo sopra il risultato vero** (1,188
  contro 0,932): accendere e spegnere il rischio a caso e' andato meglio che
  seguire la tendenza di SPY.
- L'ipotesi del doppio momentum e' respinta al contrario: il filtro assoluto vale
  +0,314 di Sharpe quando NON scegli e -0,086 quando scegli.

**Limite dichiarato:** la finestra di collaudo e' 435 sedute, l'errore standard di
uno Sharpe li' e' ~0,7, dello stesso ordine dei divari misurati. E' escluso un
vantaggio grande, non uno piccolo. E la finestra e' ormai consumata da cinque
ispezioni: una settima famiglia li' dentro vuole una soglia piu' severa.

Tutto in `~/Scrivania/trading-jeff/STATO.md` e `risultati/RESOCONTO.md`.
Il sunto mandato a Jeff e' in `PER_JEFF.md`.

Vedi [[trading-jeff-su-btc]].
