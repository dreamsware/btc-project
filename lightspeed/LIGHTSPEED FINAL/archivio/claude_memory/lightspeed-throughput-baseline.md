---
name: lightspeed-throughput-baseline
description: "Throughput ~0,89 GH/s su RTX 3080, piatto da v11.9 a v11.15; 5,5x dietro RCKangaroo a hardware normalizzato, di cui 1,33x e' termico"
metadata:
  type: project
---

**Misure sullo stesso identico carico (self-test 48 bit, 157.953.294.336 hop, RTX 3080 68 SM):**

```
v11.9    round  174.9 s   0.903 GH/s
v11.13   round  200.9 s   0.786 GH/s   <- run anomalo, non la norma
v11.14   round  176.1 s   0.897 GH/s
v11.15   round  179.1 s   0.882 GH/s
```

**Il throughput e' PIATTO a ~0,89 GH/s da v11.9 a v11.15.** Nessuna delle patch recenti lo ha
mosso, e il fix OOM di v11.14 **non** ha dato il +14% che sembrava: quel confronto era contro il
run anomalo v11.13. Del fix OOM restano i guadagni reali — RSS 5,41 -> 2,04 GiB, `verify+audit`
5230 -> 3225 ms. Prima di attribuire un guadagno di velocita' a una patch, confrontare con la
**banda** 174-179 s, non con un singolo run.

## Confronto con RCKangaroo, normalizzato per hardware

MH/s per SM per GHz — toglie di mezzo il numero di SM e il clock:

```
Lightspeed  RTX 3080 (0.89 GH/s / 68 SM / 1.594 GHz) :   8.21
RCKangaroo  RTX 4090 (14.5 GH/s / 128 SM / 2.52 GHz) :  44.95
-> 5.5x dietro
```

Scomposizione del 5,5x:
- **1,33x e' termico**: clock reale 1594 MHz su 2115 max = 75%, a 85 C, con throttling attivo.
  Si recupera con raffreddamento o power limit, senza toccare il codice.
- **4,1x e' il kernel**: `kernelA_rcstyle16` usa 40.960 B di shared per blocco -> 2 blocchi/SM sul
  budget da ~100 KB. Il vincolo e' la **shared**, non i 126 registri. RCKangaroo v4.0 usa kernel
  turbo in assembly con triple-Montgomery (inversione al ~3% delle risorse).

## L'altro fattore, che e' senza misura

`tempo = K * sqrt(N) / throughput`. Sul throughput siamo 5,5x dietro e lo sappiamo. Su K:

- RCKangaroo: **K = 1,15** (SOTA v2, pubblicato).
- Noi: **non misurato**. Il 13314 viene dal self-test a `DP_MODULUS=1024` forzato nel config, che
  scavalca l'auto-sizer: misura quella configurazione, non il solver
  (vedi [[selftest-48-does-not-exercise-dp-sizing]]). L'1,40 e' una previsione mai validata
  (vedi [[kvalidate-76-never-completed]]).
- E [[wild-kangaroos-produce-almost-no-dps]] suggerisce che il K reale possa essere molto peggiore,
  perche' il matching cross-type potrebbe non avvenire affatto.

Scala: 1,70e20 hop con K=1,15; 2,07e20 con 1,40; 3,10e20 con 2,10.

**Why:** il divario col riferimento e' il criterio con cui si decide su cosa lavorare, e finora era
stimato su una misura sbagliata (il vecchio "156 registri / 144 W / la scheda stalla" veniva dal
kernel sbagliato e da un campionamento a vuoto — vedi
[[occupancy-measured-on-the-wrong-kernel]] e [[gpu-is-thermally-throttled-not-stalling]]).

**How to apply:** ottimizzare il throughput ha senso solo dopo aver stabilito se i canguri wild
camminano: accelerare una macchina che non sta facendo il lavoro statistico non serve a niente.


**Rettifica 31 agosto 2026.** Le cifre qui sopra sono state misurate con il
branco sovradimensionato (19,3 milioni di canguri): vedi
[[herd-size-was-the-K-bug]]. La parte algoritmica di quel divario e' sparita —
K da 4296 a 2,61. Quello che resta e' il **solo** divario di throughput, 5,5x,
e quello e' ancora valido perche' misura hop al secondo, non hop necessari:
1,33x termico + 4,1x kernel. Totale contro RCKangaroo oggi: ~12,5x, non 20.000x.
