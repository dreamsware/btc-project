---
name: jeff-v0-2-2-corretta
description: "La v0.2.1 di Jeff e stata corretta come v0.2.2 il 19/09/2026: codice sano e sicuro, ma la strategia perde 20/20 e lo sweep non ha segnale"
metadata:
  type: project
---

19/09/2026. La v0.2.1 di Jeff (zip `trading-jeff-v0_2_1_fresh.zip`, unica copia, nel
progetto) e fusa e poi corretta come **v0.2.2** in `~/Scrivania/trading-jeff`.
Solo correzioni: `strategies.py` non e toccato, la strategia resta di Jeff.

Ora e sicuro seguire il README di Jeff dall'inizio alla fine: `run_download.py`
passa a `download_bars.py` e salta i 20 simboli presenti (sha256 intatti,
verificato col lancio vero). Stato di prima in `superato/v0_2_1_prima_delle_correzioni/`.

Numeri sul motore corretto: strategia di Jeff 20/20 in perdita, mediana 1,28 $ su
500; compra-e-tieni 791 $. Nessuna delle quattro letture del conflitto dei segnali
guadagna su un solo simbolo. Lo sweep GPU causale ha 38/400 celle sopra i costi,
ma sono deriva: **0/400** battono una barra qualsiasi di piu dei 4 bp di costo.

**Why:** i conti v0.2.1 (20/20 sotto zero, sweep 351/400) erano artefatti di leva
nascosta e sguardo nel futuro; chi li rilegge non deve prenderli per buoni.
**How to apply:** tre decisioni aspettano Jeff, scritte in `PER_JEFF_v0_2_2.md`
(conflitto dei segnali, backtest di portafoglio con allocatore 25% contro 90%, ore
regolari). Non scegliere la variante "meno peggio" al posto suo: sono quattro
sguardi in campione su una finestra gia consumata. La porta numpy per le varianti
e in `risultati/varianti_v0_2_2_motore.py`.

Vedi [[trading-jeff-su-btc]] e [[ricerca-trasversale-etf-chiusa]].
