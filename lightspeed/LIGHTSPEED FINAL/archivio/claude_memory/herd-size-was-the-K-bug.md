---
name: herd-size-was-the-K-bug
description: il K da 4296 era il branco sovradimensionato; con 786.432 canguri e DP=4 il K misurato su 60 chiavi casuali e' 3,50 — 1200x di lavoro in meno
metadata:
  type: project
---

Misurato il 31 agosto 2026 sul self-test a 48 bit, binario v11.19 invariato:

    19.281.408 canguri, DP=1024  ->  K = 4296      5,1e10 hop, 187 s
       786.432 canguri, DP=4     ->  K = 3,50      (media su 60 chiavi casuali)

**1200 volte meno lavoro, senza toccare una riga del solver.** Il throughput
grezzo non e' cambiato: sono cambiati gli hop necessari.

**Why:** l'auto-sizer sceglie il branco riempiendo la VRAM
(`main.cu:358-451`, "kangaroos 6436 MB"), non guardando l'intervallo. Il tetto
che ridurrebbe i canguri esiste — `calculate_optimal_dp_modulus(..., &max_kang)`
a `main.cu:459` — ma sta dentro `if (dp_auto && ...)`. Il self-test fissa
`DP_MODULUS=1024` a mano, quindi `dp_auto` e' falso e **il tetto non viene mai
applicato**. Il programma lo aveva pure stampato in ogni run:

    [DP_CHECK] fill=0.1%  overhead ratio=2353.688 -> K_effective=2354.84
    [WARNING] overhead ratio 2353.7 means ~2048x more work than SOTA.
    [WARNING] Only TAME in hash table — no cross-type collision possible!

**How to apply:** ogni numero di riferimento misurato prima del 31/08 e' stato
preso in configurazione patologica: lo 0,89 GH/s, il K=4296, il "3700x
dall'ottimo". Vanno rifatti. Il conteggio hop e' invece affidabile: calibrato
contro il nominale con un bersaglio senza soluzione, errore 0,04%
(50.312.536 misurati contro 50.331.648 nominali).
Quadro onesto oggi: K 3,50 contro 1,15 di SOTA v2 (3,0x) e 2,10 del classico
3 vie: siamo PEGGIO del classico di 1,7x, pur avendo la negation map nel kernel
vivo. La stima a 2,61 pubblicata prima veniva da sole 12 chiavi ed era bassa
per caso: con 60 chiavi la media e' 3,50, IC95 [2,99-4,02]. Il lavoro che resta e' il kernel.
Vedi [[k-measurement-needs-random-keys]] e
[[k-effective-independent-of-dp-sizing]].
