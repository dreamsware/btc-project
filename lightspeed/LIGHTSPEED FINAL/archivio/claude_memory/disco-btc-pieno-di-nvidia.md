---
name: disco-btc-pieno-di-nvidia
description: Su btc il disco si riempie di NVIDIA (23 GB fra toolkit, Nsight e installer), non di dati di progetto
metadata:
  type: project
---

Il 06/09/2026 il disco di btc era pieno al 98% (1,1 GB liberi su 58) e la home
c'entrava poco: 23 GB erano roba NVIDIA. Due toolkit CUDA completi (12.6 e 13.1,
9,8 GB), le librerie del driver (4,6 GB), **quattro** versioni di Nsight
Compute/Systems (4,3 GB), il repo locale dell'installer CUDA 12.2 mai cancellato
(3,1 GB) e i moduli dkms ricompilati per ogni kernel (927 MB). Piu 5 GB di snap.

Recuperati 8,3 GB (ora 9,6 liberi) togliendo: cache pip/npm/apt/journal, il repo
installer 12.2 con la sua voce in sources.list.d, i Nsight 2024.3.2 e 2024.5.1
(portano via solo i metapacchetti `cuda-tools-12-6`, il compilatore resta), le
build dkms di 5 kernel non piu installati, 9 cartelle moduli orfane e una ISO di
Ubuntu da 547 MB dimenticata nella condivisa.

**Trappola da verificare prima di toccare CUDA 12.6:** `/usr/bin/nvcc` e la 12.0
dei pacchetti Ubuntu, mentre `/usr/local/cuda` punta alla 13.1. Se un Makefile
chiama `nvcc` nudo compila con la 12.0, non con quella che sembra attiva.

Vedi [[trading-jeff-su-btc]].
