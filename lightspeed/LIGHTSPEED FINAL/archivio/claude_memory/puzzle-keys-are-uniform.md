---
name: puzzle-keys-are-uniform
description: le 83 chiavi puzzle note sono uniformi nel loro intervallo; il range non si puo' stringere e non c'e' struttura del generatore
metadata:
  type: project
---

Batteria di test sulle 83 chiavi verificate (31 agosto 2026,
`PUZZLE_DATASET/script/analisi_statistica.py`, esito in
`dati/analisi_statistica.txt`):

    Kolmogorov-Smirnov D = 0,0747 (critico 0,1493)        uniforme
    chi-quadro 8 celle = 7,70 (critico 14,07)             uniforme
    media 0,504, z = +0,13                                normale
    Spearman indice/valore +0,121, t = 1,10               nessuna
    autocorrelazione ritardo 1: +0,024                    nessuna
    troncatura di un valore comune                        respinta
    bit bassi (mod 2,3,5,7)                               puliti

**Why:** la speranza era stringere il range: ogni bit escluso fa risparmiare
sqrt(2) al kangaroo. Non c'e' niente da escludere, e si vede a occhio prima
ancora che con i test — il #69 sta allo 0,72% dal fondo del suo intervallo, il
#60 al 96,9%, il #1 e il #4 esattamente a zero. Gli estremi sono occupati.

**How to apply:** non tagliare il range dei bersagli, e non chiedere test
statistici gia' fatti. Due trappole in cui sono caduto e che restano valide:
(1) "i primi n bit di key_m coincidono con key_n" capita per caso con
probabilita' 2^-(n-1), quindi sui puzzle piccoli sempre: 155 coincidenze
osservate contro 162 attese, non e' struttura; (2) il guadagno da
restringimento va calcolato con rischio 1-w sotto uniformita', non con la quota
empirica — col modello giusto il massimo e' il 2%, ed e' solo il costo a radice
del kangaroo, non una proprieta' dei puzzle.
L'unico test fuori soglia e' un singolo bit (offset 9, z = -3,25, p corretta
~2,8%) con i vicini puliti: somiglia al rumore, e comunque varrebbe il 7%
contro il 3700x che ci separa dall'ottimo. Vedi [[puzzle-dataset-160]] e
[[nonce-road-closed-rfc6979]]; il lavoro vero e'
[[k-effective-independent-of-dp-sizing]].
