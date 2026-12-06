---
name: rckangaroo-misurato-sulla-nostra-3080
description: RCKangaroo v3.1 compilato e misurato sulla NOSTRA 3080 — K medio 1,477 e 2,37 GH/s; il divario reale e' 2,0x di kernel e 1,2x di K, non 30x
metadata:
  type: project
---

Misurato il 31 agosto 2026. Codice in `/srv/condivisa/RCKANGAROO_BENCH/` (cartella
separata, nessun contatto col nostro progetto).

**La versione da usare e' la v3.1**, non la v4.0: dalla v4.0 i kernel sono SASS scritto a
mano, distribuiti come `kernel_sm89.cubin` e `kernel_sm120.cubin`. Non esiste un cubin per
sm_86 e il caricamento e' incondizionato (`GpuKang.cpp:55-59`), quindi **la v4.0 non gira
su Ampere**. La v3.1 e' CUDA puro. Build:
`make NVCC=/usr/local/cuda-13.1/bin/nvcc CUDA_PATH=/usr/local/cuda-13.1 NVCCFLAGS="-O3 -gencode=arch=compute_86,code=sm_86"`
Benchmark: `./rckangaroo -gpu 0 -dp 16 -range 76` (senza -pubkey risolve chiavi casuali e
riporta K medio).

    LORO (v3.1 CUDA, RTX 3080):  K medio 1,477 su 12 punti | 2,37 GH/s mediana (227 campioni)
    NOI  (v11.19,   RTX 3080):   K 1,74 mediana su 60 chiavi | 1,30 GH/s
    -> divario: 1,82x throughput, 1,18x K, ~2,15x totale

**Why:** i 14,5 GH/s del loro README sono i kernel SASS per 4090/5090, non confrontabili.
Sulla stessa scheda e con lo stesso tipo di kernel il divario e' poco piu' di 2x, non i
30x che avevo stimato impilando male le normalizzazioni.

**How to apply:** la loro geometria per Ampere e' esplicita in `defs.h`
(`BLOCK_SIZE 512`, `PNT_GROUP_CNT 64`, `launch_bounds(BLOCK_SIZE,1)`,
`KernelA_LDS = 64*JMP_CNT + 16*BlockSize = 40.960 B`). Due conferme e una smentita:
- **occupancy 33% e shared 40.960 B sono IDENTICHE alle nostre**: il riferimento non prova
  nemmeno ad alzare l'occupancy, conferma [[occupancy-is-not-the-lever]];
- **la loro geometria NON e' trasferibile**: con 512 thread, K=64 e 2.227.200 canguri il
  nostro kernel fa 1,194 GH/s contro i nostri 1,307 con 256/K=8/393k. K=64 da solo ci
  dimezza (0,588);
- quindi il 2x residuo e' **implementazione del kernel**, isolato: non occupancy, non
  shared, non dimensione blocco, non batch, non numero di canguri.
Loro hanno in piu' `MD_LEN 10`, il buffer per il rilevamento dei cicli della Parte 2 della
ricerca, che noi non abbiamo. E il loro K oscilla come il nostro (0,754 - 2,562 su 12
punti): la dispersione e' del metodo, non un nostro difetto.
