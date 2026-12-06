---
name: divario-scomposto-istruzioni-per-hop
description: il divario con RCKangaroo e' 1,63x di istruzioni eseguite per hop piu' 1,12x di emissione — non occupancy, non memoria, non configurazione
metadata:
  type: project
---

Misurato il 31 agosto 2026 con ncu su entrambi i binari, stessa RTX 3080:

    noi  (rcstyle8):  1,339e12 istruzioni-thread / 4,03e8 hop = 3.326 per hop
    loro (KernelA):   4,551e12 istruzioni-thread / 2,23e9 hop = 2.042 per hop
                                                                -----
                                                                1,63x

    throughput reale: 1,30 contro 2,37 GH/s = 1,82x
    -> 1,63x viene dal numero di istruzioni, 1,12x dall'efficienza di emissione

**Why:** non vanno piu' veloci, fanno meno lavoro. Un hop richiede ~6 operazioni
pesanti (5 moltiplicazioni modulari + 1 quadrato); a ~200 istruzioni ciascuna il
minimo teorico e' ~1.200. Loro stanno a 1,7x quel minimo, noi a 2,8x. Non e' un
abisso, e' pulizia su codice che gia' conosciamo.

**How to apply — cose gia' escluse con misure, non ripeterle:**
- **vettorizzazione int4**: nvcc la fa gia' da solo, 138 accessi locali su 199
  sono LDL.128/STL.128. Nel loro kernel idem.
- **`__noinline__`**: le funzioni marcate cosi' (field_mul_ptx, field_mul,
  field_sqr) NON sono quelle del kernel vivo. rcstyle_core usa `field_mul_i` e
  `field_sqr_ptx`, gia' `__forceinline__`. Cambiarle non farebbe nulla.
- **la loro geometria** (BLOCK_SIZE 512, PNT_GROUP_CNT 64): sul nostro kernel
  peggiora — 1,194 GH/s contro i nostri 1,307 con 256/K=8.
- **occupancy e shared**: loro usano 33% e 40.960 B identici ai nostri.
Resta da confrontare riga per riga: 21 istruzioni CALL nel nostro SASS contro 3
nel loro, e 9.336 istruzioni statiche contro 3.584. Entrambi i sorgenti sono
sulla macchina, [[rckangaroo-misurato-sulla-nostra-3080]].

**Aritmetica di dove si arriva** (tempo = K/throughput):
    oggi                              K 1,74  1,30 GH/s  2,15x piu' lenti
    pareggiando le istruzioni         K 1,74  2,37       1,18x piu' lenti
    solo SOTA+ senza il kernel        K 1,02  1,30       1,26x piu' lenti
    istruzioni pari + SOTA+           K 1,02  2,20       1,34x PIU' VELOCI
Nessuna delle due da sola basta. E SOTA+ (punto secondo gratis, K~1,02) e'
descritto nella Parte 1 della ricerca di RetiredCoder ma **RCKangaroo non lo
implementa**: e' l'unico punto dove si puo' essere migliori invece che pari.
