---
name: riduzione-intervallo-impossibile
description: "Un passo algebrico che restringe l'intervallo prima del kangaroo non puo' esistere: per auto-riduzione e' gia' un solutore completo del DLP — risposta all'idea di Jeff del 03/09"
metadata:
  type: project
---

Jeff (3 settembre 2026, 03:31–03:39) propone: un **passo di preelaborazione
algebrica** che riduca l'intervallo da 139 a 80 bit, poi Lightspeed finisce.
"If we can develop the program that will reduce the interval bit size to 80 bits,
it will be ground breaking."

**Non puo' esistere come passo separato ed economico.** Dimostrazione in tre righe:

Sia `A` un algoritmo che, dati `E, G, Q=kG` e un intervallo `I` di taglia `2^b`
con `k in I`, restituisce `I'` di taglia `2^(b-t)` con `k in I'`, in tempo `T`.
Allora `A` risolve il problema intero: applicalo, ricentra (`Q' = Q - cG` con `c`
estremo sinistro di `I'`), riapplicalo. Da 139 bit: 139 -> 80 -> 21, poi BSGS in
`2^11`. Costo totale `2T`.

Il limite generico di Shoup impone `Omega(sqrt(N)) = 2^69.5` per un intervallo di
`2^139`. Quindi `T >= ~2^68.5`: **A costa almeno quanto far girare Lightspeed
sull'intervallo intero.** Non c'e' spazio per il fattore `7,6e8` richiesto
(139 -> 80 bit = 59 bit).

L'unica via d'uscita e' che `A` sia **non generico**, cioe' usi l'equazione della
curva — ma quello e' index calculus, e un index calculus che funziona restituisce
`k` direttamente: Lightspeed non serve piu'. **Le due meta' del piano collassano
in una.**

Nell'altro verso non compone lo stesso: l'intervallo non aiuta l'index calculus.
Sapere `k < 2^139` sono 117 bit di informazione, ma raccolta di relazioni e
algebra lineare recuperano `k mod n` comunque — la base di fattori, il numero di
relazioni e la matrice non si riducono.

**Why:** il premio pero' e' reale, e va detto. L'index calculus non sfrutta
l'intervallo, quindi per servire sui puzzle deve battere `2^69.5`. Un vero
`L_p[1/3, c]` su `p ~ 2^256` darebbe `~2^47` (c=1,92) o `~2^61` (c=2,50):
**sotto** `2^69.5`. Se la strada dei polinomi di sommazione e' reale non aiuta i
puzzle, li chiude. Quindi l'obiettivo di Jeff e' giusto, e' il meccanismo a dover
cambiare.

**How to apply:** non costruire un riduttore di intervallo. L'unica misura che
decide resta il **first fall degree** di [[esperimento-2-semaev-avviato]], e il
pipeline e' gia' provato corretto in
[[index-calculus-funziona-su-curva-giocattolo]]. Numeri di riferimento misurati
(K=1,73 mediano / 2,12 medio, 1,37 GH/s, una 3080): 80 bit = 23-28 minuti,
#140 = 34.000-41.000 anni. Risposta completa in
`/srv/condivisa/FOR_JEFF_interval_reduction.md`.
Correzioni sugli strumenti: brainflayer inapplicabile (le chiavi sono uniformi,
[[puzzle-keys-are-uniform]]), bitcrack e' `O(N)` non `O(sqrt N)`, e i
sotto-intervalli disgiunti perdono `sqrt(s)` contro un DP store condiviso
([[lightspeed-remaining-work]]).
