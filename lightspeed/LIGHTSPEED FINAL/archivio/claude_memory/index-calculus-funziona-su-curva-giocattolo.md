---
name: index-calculus-funziona-su-curva-giocattolo
description: La strada di Jeff (index calculus alla Gaudry-Semaev) ha recuperato davvero una chiave su E/F_13^3 in 25 s — il pipeline e' completo e corretto, ma la decomposizione e' ancora a forza bruta
metadata:
  type: project
---

3 settembre 2026, 01:50. `/srv/condivisa/ESPERIMENTO_2/script/fase1_indexcalculus.py`
implementa il pipeline **intero** dell'index calculus alla Gaudry-Semaev e lo fa
girare su una curva giocattolo:

```
campo            F_13^3  (2197 elementi), curva di ordine primo N = 2137
base di fattori  4 punti (x nel sottocampo F_13)
relazioni        6, raccolte in 169 tentativi
algebra lineare  nucleo sinistro mod N
k recuperato     1556        k vero  1556        RECUPERATA
tempo            25 s
```

**Cosa dimostra:** il metodo non e' teorico. Su campo di **estensione** recupera
davvero un logaritmo discreto, e il pipeline (base di fattori -> raccolta
relazioni coi polinomi di sommazione -> algebra lineare) e' corretto e completo.
La strada di Jeff **e' la strada #2** del nostro elenco: ci e' arrivato per conto
suo, ragionando sulla memoria.

**Cosa NON dimostra:** la decomposizione qui e' a **forza bruta** sulle x del
sottocampo, non con le basi di Groebner. Quindi i tempi non dicono niente sullo
scaling, e il risultato non si trasferisce a secp256k1 (campo primo: nessun
sottocampo, nessuna equazione regalata dalla restrizione di Weil).

**Why:** serve per rispondere a Jeff con un numero invece che con un'opinione. La
domanda che conta e' la sua: *where is the breaking point* — cioe' a che taglia
l'index calculus supera rho/BSGS. Se il sorpasso non arriva a taglie
raggiungibili, la strada e' teoricamente viva e praticamente morta.

**How to apply:** il prossimo passo e' l'unico che conta — sostituire la forza
bruta con `msolve` sul sistema di Weil e misurare il grado a cui la base collassa
al crescere di p. Muro gia' misurato su questa macchina: **S_6 non si scrive**
(su Q Flint va OOM, su F_32003 muore dopo 10m47s con 5,5 GB residenti), quindi
m=5 e' il limite locale. Vedi [[esperimento-2-semaev-avviato]] e
[[btc-hard-reset-under-gpu-load]] (gira su CPU/RAM, non tocca la GPU, ma la
macchina si resetta lo stesso).
