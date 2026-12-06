---
name: oom-kill-pinned-kangaroo-copy
description: "btc ha 7,7 GiB di RAM e main.cu teneva 2,59 GiB pinned per leggere 2 kangaroo: l'OOM-killer ha abbattuto il solver trascinando giu journald e la sessione grafica. Risolto in v11.14"
metadata:
  type: project
---

**Incidente accertato del 30/08/2026, ore 19:06 su btc. Risolto in v11.14 il 30/08 alle 19:25.**
Non era un bug del solver: era la RAM host.

## La causa

`main.cu` allocava, con il commento *"Copy kangaroos from GPU 0 to host (for info display / tests)"*:

```c
CHECK_CUDA(cudaMallocHost(&h_kangaroos, sizeof(Kangaroo) * gpus[0].kangaroos));
```

`sizeof(Kangaroo)` = **144 byte** (`Point_Device_Jacobian` 104 + `distance` 32 + 8 di flag,
`include/kangaroo_types.h`). Con 19.281.408 kangaroo (self-test 48 bit) sono **2,59 GiB di memoria
host pinned**, quindi **non swappabile**, tenuti per tutta la durata del run e **ricopiati
interamente da GPU a host a ogni round**.

Attenzione ai numeri, perche e facile sbagliarli: **2,59 GiB e la copia pinned**; i **5,41 GiB**
di `anon-rss` che compaiono nel messaggio dell'OOM-killer sono il **processo intero** (2,59 di
copia + ~1 GiB di tabella hash CPU, `hash_capacity * num_gpus * 2` voci da 64 B + contesto CUDA).
btc ha **7,7 GiB di RAM** e 3,7 GiB di swap, che sulla memoria pinned non aiuta.

A cosa serviva davvero quell'array: **due elementi**, indice `0` e indice `num_tame`.
`src/tests.cpp` (`test_drift`) e `src/info_range.cpp` (`print_info_range`). Gli altri due test che
scorrevano l'array (`test_tame_stride`, `test_wild_range`) sono commentati in `run_all_tests`.

## La catena dell'incidente (da journalctl, non ipotizzata)

`lightspeed_core` a anon-rss 5.672.612 kB -> `systemd invoked oom-killer` -> `Out of memory: Killed
process 35996 (lightspeed_core)` -> journald resta bloccato, `Watchdog timeout (limit 3min)` ->
ucciso con SIGABRT (da cui `/var/crash/_usr_lib_systemd_systemd-journald.0.crash` e il popup di
errore sulla scrivania) -> `user-1000.journal corrupted, renaming and replacing` -> il terminale
VS Code da cui era stato lanciato perde un processo (`snap.code.code-....scope: Failed with result
'oom-kill'`) -> sessione grafica riavviata alle 19:09.

**Il popup accusa journald, ma journald e la vittima.** Non perdere tempo su systemd.

## Il fix (v11.14)

`copy_kangaroo_probe()` in main.cu riempie un buffer pinned di **2 elementi** (288 B) con due
`cudaMemcpy` da un elemento: `[0]` = kangaroo 0 (primo tame), `[1]` = kangaroo `num_tame` (primo
wild). `test_drift()` prende i due kangaroo per riferimento; `print_info_range()` legge `[0]` e
`[1]`. Sparisce anche il trasferimento da 2,59 GiB per round, che era buona parte dei ~5,2 s di
`verify+audit`.

## Verifica misurata (self-test 48 bit, 30/08/2026 19:33)

|                    | v11.13        | v11.14        |
|--------------------|---------------|---------------|
| picco RSS          | 5,41 GiB (OOM)| **2,04 GiB**  |
| RAM libera nel run | ~1,8 GiB      | **4,4 GiB**   |
| `verify+audit`/round | 5230 ms     | **3225 ms**   |
| tempo di round     | 200.877 ms    | **176.112 ms**|
| throughput         | 0,786 GH/s    | **0,897 GH/s**|

Chiave ritrovata esatta (`db22d0e56040`), `[HT_SELFTEST] ALL PASS`, `[ALL BASIC TESTS PASSED]`.
`K_effective` invariato a 13314.467, come atteso: il fix non tocca la matematica.

Nota sul guadagno di velocita: in quel run il clock medio era **piu basso** (1300 MHz contro 1591,
minimo 840), eppure il round e stato piu veloce di 25 s. Quindi il guadagno non e varianza termica
favorevole — e la sparizione del trasferimento da 2,59 GiB per round e della pressione della
memoria pinned sul driver.

**Why:** su questa macchina la RAM host, non la VRAM, e il vincolo che fa cadere tutto — e cade in
modo mascherato, incolpando un servizio di sistema estraneo.

**How to apply:** non lanciare il solver dal terminale integrato di VS Code, il cgroup dello snap
alza `oom_score_adj` e ci si porta dietro l'editor. Se in futuro si riabilitano i test che scorrono
l'array intero, devono copiarsi da soli l'intervallo che gli serve: il buffer ha due elementi.
Vedi [[lightspeed-throughput-baseline]] e [[gpu-is-thermally-throttled-not-stalling]].
