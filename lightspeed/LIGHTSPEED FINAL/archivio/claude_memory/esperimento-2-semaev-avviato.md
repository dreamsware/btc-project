---
name: esperimento-2-semaev-avviato
description: L'esperimento sul first fall degree dei polinomi di Semaev e' partito su questa macchina; S3-S5 generati e misurati
metadata:
  type: project
---

Avviato il 3 settembre 2026 in `/srv/condivisa/ESPERIMENTO_2/{script,dati,log}`.
Misura se il **first fall degree** dei polinomi di sommazione di Semaev resta
limitato al crescere di n (congettura di Semaev 2015) o cresce (Kosters-Yeo 2015).
E' l'unica delle sei strade rimaste dove qualche migliaio di dollari compra una
risposta, e il risultato e' pubblicabile in entrambi i casi.

Installati e verificati su questa macchina: `msolve` 0.6.5, `Singular`, sympy 1.12,
numpy 1.26.4. Nessuna CUDA coinvolta: gira su CPU e RAM.

Polinomi generati per `y^2 = x^3 + 7` con la ricorsione
`S_{n+1} = Res_X(S_n(.., X), S_3(x_n, x_{n+1}, X))`, misurati davvero:

```
      grado/var   grado tot   termini      limite teorico
S_3       2           4             9              27
S_4       4          12           191             625
S_5       8          32        18.882          59.049
S_6      16          80      ~7 milioni     24,1 milioni
S_7      32         192          --         42,6 miliardi   <- fuori portata
```

**Why:** il muro non e' congetturale, e' aritmetico: una decomposizione in m punti
richiede `S_{m+1}`, quindi m=5 e' al limite e m=6 non si scrive. Serve a non
promettere a Jeff piu' di quanto la macchina possa dare.

**How to apply:** prossimo passo, curve giocattolo su `F_p` con p crescente,
risolvere i sistemi di decomposizione con msolve e registrare il grado a cui la
base collassa. L'istanza AWS da 4 TB (~26 $/h) serve solo se le taglie piccole non
decidono gia'. Risposta completa a Jeff in
`/srv/condivisa/FOR_JEFF_group_order_and_semaev.md`.
