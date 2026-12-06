# LEGGIMI PRIMA — Lightspeed v11.9

**Cartella:** `C:\Users\fabio\Desktop\JEFF\FABIO\LS_v.11.8 multigpu` (copia di lavoro buona)
**Versione:** 11.9 — definita in `include/version.h`, **da bumpare a ogni aggiornamento**
**Data:** 29/08/2026
**Stato:** modificato, **mai compilato** — la build va fatta sul box Linux

---

## 0. In una riga

Il solver aveva un bug che rendeva **impossibile** trovare la chiave anche trovando la collisione
giusta, e girava a **~43 volte** il lavoro necessario. Entrambe le cose sono corrette. Niente è
ancora stato compilato né testato.

---

## 1. Contesto: il Puzzle #135 è stato risolto

### Verificato on-chain

| | |
|---|---|
| Data | **28 luglio 2026, 08:20:16 UTC** |
| Blocco | 959946 |
| TX | `817535430c600810080662dd425a2e335f771effd950d28fc443bce4a92fa812` |
| Da → a | `16RGFo6hjq9ym6Pj7N5H7L1NR1rVPJyw2v` → `1Prestige1zSYorBdz94KA2UbJW3hYLTn4` |
| Importo | 3 input P2PKH, 13,50000000 BTC esatti |

Non è una dichiarazione: gli scriptSig della transazione **espongono la pubkey bersaglio**
`02145d2611c823a396ef6712ce0f712f09b9b4f3135e3e0aa3230fb9b6d08d1e16` con firma ECDSA valida. La
chiave privata è stata realmente recuperata.

Lo stesso indirizzo `1Prestige…` aveva incassato il **#130** nel blocco 862493 (23/09/2024,
tx `91ec88f5…621a`): stessa entità, due solve.

**Conseguenza operativa: `config.txt` punta ancora al #135.** Bersaglio morto da 13 mesi.

### La chiave privata NON è pubblica

Su `btcpuzzle.info` la colonna *Private key* è popolata per 115, 120, 125, 130 — **vuota per il
135**. Non esiste un vettore di test "ufficiale" a 135 bit.

> ⚠️ **Trappola.** Gira una chiave `0000000000000000000000000000000000060f4d11574f5deee49961d9609ac6`
> attribuita al #135 da estrazioni automatiche. **È del puzzle #115**, 115 bit, disallineamento di
> riga nella tabella sorgente. Non usarla come vettore di test.

Per questo ho generato un bersaglio nostro a chiave nota (vedi §4).

---

## 2. Cosa ha fatto RetiredCoder (RCKangaroo)

Repo: `github.com/RetiredC/RCKangaroo` — GPLv3, linguaggio dichiarato Assembly.
Profilo `github.com/RetiredC`: 4 repo (RCKangaroo, Kang-1, Kang-2, RCAsm), bio che rivendica
esplicitamente `#120, #125, #130, #135`.

### La mollica di pane più informativa

> **La release v4.0 con i turbo kernel in assembly è datata 28 luglio 2026 — lo stesso giorno
> dello sweep.** Ha pubblicato l'arma il giorno in cui ha incassato.

### Parametri pubblicati (verificati sul README)

| Voce | Valore |
|---|---|
| Metodo | SOTA v2 (kangaroo con simmetria) |
| **K** | **1,15** — 1,8× meno operazioni del classico K=2,10 |
| Varianti K | Classic 2,10 · 3-way 1,60 · Mirror 1,30 · SOTA 1,15 · SOTA+ ~1,0 |
| **DP bits ammessi** | **14 … 32** |
| Range | 32 … 170 bit |
| Throughput | **14,5 GH/s su RTX 4090**, **19,3 GH/s su RTX 5090** (turbo kernel) |
| Turbo kernel | Assembly puro via RCAsm, "triple Montgomery trick": l'inversa scende al ~3% delle risorse ed esce dal main loop |
| `-tames` | Genera i tame una volta e li **riusa**: dipendono solo dal range, non dalla pubkey |

### Dichiarato ma NON verificato

- «400 GPU classe 4090 per 2 mesi» per il **#130** — riportato de relato su Habr («по его словам»)
- «5 mesi su 200 GPU» per il #135 — **nessuna fonte primaria trovata**
- Annuncio di ritiro e invito a passare al #140 — **non confermato**

### Il conto che non torna, e cosa suggerisce

Il #135 costa `2^2,5 ≈ 5,66×` il #130. Da 400 GPU × 2 mesi si estrapolano **~377 GPU-anni**, cioè
**~22 mesi su 200 GPU**. Anche dimezzando per i turbo kernel restano ~11 mesi.

I «5 mesi» tornano solo con i **tame precalcolati**: `-tames` esiste esattamente per questo. È la
seconda mollica utile, ed è la leva architetturale che a noi manca (§5).

---

## 3. Cosa ho corretto io

### 🔴 CAUSA 2 — distanza troncata a 128 bit *(il bug bloccante)*

`HashEntry` salvava solo `dist_lo` + `dist_hi`; `limbs[2]` e `limbs[3]` venivano buttati e riletti
come zero.

Sul #135: `half_range ≈ 2^133`, `stride ≈ 2^112,6`, quindi **~97% delle distanze tame supera
2^128** ed era troncato. Peggio: `dist192_to_mod_n()` riduce **mod n**, quindi una distanza
negativa viene salvata come `n − |d|`, un numero appena sotto `2^256`. Servono tutti e 4 i limb,
non 3.

**Effetto del bug:** all'arrivo di una collisione **vera**, la distanza mutilata produceva una
chiave sbagliata, il `verify_solution_kernel` la rifiutava correttamente, il codice stampava
`[GLV] FALSE POSITIVE`, azzerava il flag e proseguiva. **Il solver trovava la soluzione, la
rovinava, la scartava e ripartiva.**

**Fix:** `dist[4]`, 256 bit pieni. Verificato con test di round-trip: il layout vecchio FALLISCE,
il nuovo passa.

### 🔴 CAUSA 3 — solo una collisione per round veniva esaminata

```c
// prima — solo il primo vincitore scriveva; gli altri persi senza essere letti
if (atomicCAS(collision_found, 0, 1) == 0) { ...scrive solution... }
```

`collision_count` contava il numero **vero**, ma solo una collisione per round veniva risolta. Se
la prima era degenere e la seconda era la soluzione, **la soluzione veniva scartata senza essere
mai guardata**.

**Fix:** `collision_found` diventa un **contatore atomico di slot**; `d_solution` passa a 64 record
× 4 slot. L'host li esamina tutti e si ferma al primo che verifica contro `k·G`. Nessuna firma
cambiata: un contatore non nullo resta "vero" per tutti gli `if (flag)` esistenti.

### 🟡 CAUSA 1 — fingerprint su `limbs[0]` *(hardening, NON era la causa)*

Il test DP è `(x.limbs[0] & (dp_modulus−1)) == 0` e il fingerprint era **lo stesso limb**: con
`dp_modulus ≈ 2^46` restavano **18 bit** di entropia reale su 64.

> **Onestà: avevo dichiarato che questo causava centinaia di falsi positivi. L'ho eseguito e mi ha
> smentito.** Il bucket hash usa `limbs[2]` e `limbs[3]`, quindi due DP con lo stesso `limbs[0]`
> finiscono in bucket lontanissimi e **non vengono mai confrontati** (il probing scansiona 64
> slot). Misurato: 0 falsi positivi su 200.000 DP, anche all'85% di riempimento.

Il fix resta perché elimina una fragilità latente (~0,4 falsi positivi attesi sull'intera ricerca
→ ~1e-20) e perché rende **sano il GLV**, che è la nostra base.

**Fix:** fingerprint a 128 bit da `limbs[1..2]`, che la maschera DP non tocca. Le tre copie
incollate della funzione di hash sono state unificate in `ht_bucket_hash()` / `ht_fp_lo()` /
`ht_fp_hi()` in `gpu_hash_table.h`: è la duplicazione che aveva permesso al bug di esistere.

### 🚀 VELOCITÀ — K_effective da ~56 a 1,40

Non era il kernel. Era una costante in `main_helpers.cpp`:

```c
double min_dp = 50.0 * sqrt_range / (dp_check_interval * hash_capacity);
//              ^^^^ fattore di sicurezza 50
```

Dimensionava il DP_MODULUS perché la tabella si riempisse a **1/20** della capacità. Su 24 GB:

```
DP_MODULUS = 2^47, 36M canguri
DP emessi da OGNI canguro in tutta la ricerca: 0,024
-> solo il 2,4% dei canguri emette anche un solo DP
-> tabella hash all'1,3% di riempimento (7 GB allocati, usati per un cinquantesimo)
-> overhead ratio 48,6  ->  K_effective 49,7  contro l'1,15 di RCKangaroo
```

Il caso peggiore documentato da RetiredCoder è ratio 4,0 (71% di overhead). Eravamo a 48,6.

**Fix:** il sizing ora bilancia **memoria e overhead**, e limita il numero di canguri — oltre una
soglia, più canguri significa **più** lavoro, perché il ratio scala linearmente con essi. Share
VRAM della tabella 30% → 60%, perché una tabella più grande consente un DP più piccolo, che
consente più canguri.

| VRAM | | canguri | dp | fill | K_eff | |
|---|---|---|---|---|---|---|
| 24 GB | prima | 40.711.890 | 47 | 1,3% | **56,06** | |
| | dopo | 5.931.641 | 42 | 20,3% | **1,40** | **40× più veloce** |
| 32 GB | prima | 57.891.759 | 47 | 1,3% | 79,23 | |
| | dopo | 5.931.641 | 42 | 20,3% | **1,40** | **57× più veloce** |

DP emessi per canguro: da 0,024 a **4,60**.

> ⚠️ **Non aspettarsi altri guadagni di quell'ordine.** Il minimo teorico è ~1,15: da 1,40 resta
> il **22%**, non un altro 40×. La velocità che manca sta sull'**altro asse**, il throughput (§5).

### 🟢 Altre correzioni

**Mirror merge W+/W− classificati come `[USELESS]`, non come falsi positivi.**
Sotto la negation map ogni canguro cammina sulla classe `{P, −P}`, quindi la classe di un wild− a
offset `b` è quella di `Q' − b·G`: **wild− è wild+ con offset negato**, una sola famiglia
specchiata. Un incontro si risolve in due modi: `Q'+a = −Q'+b` (informativo, dà `2Q'`) oppure
`Q'+a = Q'−b` cioè `a = −b` (**degenere, informazione esattamente zero**). Il secondo è esatto e
si rileva con `d_wp + d_wm == 0 mod n`. Una volta fusi i due camminano identici **per sempre** e
ri-segnalano a ogni loro DP: una sola fusione produce un flusso continuo di righe. Ora è
riconosciuto, contato a parte, e salta le 12 moltiplicazioni di punto.

**Tag dell'orbita GLV.** L'orbita del match (0=identità, 1=φ, 2=φ²) è registrata in
`d_solution[3]`. La risoluzione ne deduce quale potenza di λ inverte il match e **prova il
candidato giusto per primo** invece di brute-forzare 12. Algebra verificata numericamente:
`λ² == lambda2_val`, `λ³ ≡ 1`, `λ⁻¹ == λ²`, `λ⁻² == λ` — tutte True.
Il fallback sugli altri 11 è **volutamente lasciato**: questo percorso non è mai stato eseguito su
una collisione vera, e il log dice se la predizione era giusta (`prediction: CORRECT / WRONG`).

**Re-seed dei canguri fusi — SCRITTO MA DISATTIVATO.** `ENABLE_MIRROR_RESEED 0` in `main.cu`.
Il `kang_id` è impacchettato nei bit liberi di `is_wild` (zero byte in più) e i merge vengono
rilevati e contati, ma nessun canguro viene spostato. È l'unico kernel nuovo e non è mai stato
compilato: tenerlo spento al primo build lascia i numeri leggibili.

**Self-test all'avvio.** Verifica round-trip della distanza a 256 bit ed entropia del fingerprint.
Se fallisce il programma **aborta** invece di bruciare GPU.

**Misura di K_effective.** Stampata a soluzione e scritta in `success.txt`.

**Checkpoint formato v2.** I `.bin` vecchi contengono distanze troncate: vengono rifiutati.

---

## 4. Cosa va testato — procedura

**La build non è mai stata fatta.** Su questa macchina non c'è toolchain (niente CUDA toolkit,
niente WSL, niente g++; il codice è comunque Linux-only: `unistd.h`, `__uint128_t`,
`libsecp256k1.a`, `-lnvidia-ml`).

```bash
cd ~/LS_v.11.8\ multigpu

# 1. build PULITA — obbligatorio
make clean && make 2>&1 | tee build.log

# 2. test end-to-end con risposta nota (secondi/minuti)
./lightspeed config_selftest_48.txt 2> run48.log

# 3. verifica
cat success.txt
```

> ⚠️ **`make clean` non è opzionale.** `HashEntry` è passata da 32 a 56 byte. Un `.o` vecchio
> linkato con uno nuovo darebbe **corruzione silenziosa della memoria**, non un errore di link.
> Ci sono 30 `.o` da 10,8 MB della versione vecchia.

> ⚠️ **Lancia `config_selftest_48.txt`, non `config.txt`** — quest'ultimo punta al #135 morto.

### Il vettore di test

`config_selftest_48.txt` — range 48 bit, chiave nota, verificata con `k·G`:

```
PUBLIC_KEY   023bb2754a7735f2923135f12ec3e70e517bf539b7bbb20e0c510cf20b35aedb72
RANGE        2^47 … 2^48-1
CHIAVE VERA  db22d0e56040
```

Qualsiasi altro output significa che la catena collisione→chiave è ancora rotta.
Risolve anche la domanda di Willy *"corretto rispetto a quale punto"*: **il riferimento è la
pubkey del config**, e ora ne abbiamo una di cui conosciamo la risposta.

### Cosa deve uscire

```
[VERSION] Lightspeed v11.9
[HT_SELFTEST] cross-type collision detected : PASS
[HT_SELFTEST] 256-bit distance round-trip   : PASS
[HT_SELFTEST] fingerprint entropy (limbs[0]): PASS
[HT_SELFTEST] result: ALL PASS
[DP_SIZING] overhead ratio=0.250  ->  K_effective=1.40  (SOTA=1.15)
...
Private Key Found!  (hex): 0000...db22d0e56040
[K_MEASURE] K_effective = X.XXX   (SOTA v2 = 1.15, classic 3-way = 2.10)
```

### Come leggere il contatore delle collisioni

```
[COLL_CNT r42] cross-type matches=8134 | useless(mirror)=8102 | false positives=32 | reseeded=0
```

`cross-type matches` è il numero **vero** — prima si vedeva una riga FALSE POSITIVE per round
mentre questo poteva dire migliaia.

| Cosa vedi | Cosa significa |
|---|---|
| `useless` domina, `false positives` ≈ 0 | Era tutto artefatto della negation map → **accendi `ENABLE_MIRROR_RESEED`** |
| `false positives` resta alto | C'è dell'altro. I log ora portano orbita, tipi, flag inv, id canguri |
| `matches` ≫ `useless + false positives` | Stanno saturando i 64 slot → alza `MAX_COLLISION_RECORDS` |

Comando rapido:
```bash
grep -E 'VERSION|HT_SELFTEST|DP_SIZING|COLL_CNT|K_MEASURE|USELESS|error' build.log run48.log
```

---

## 5. Cosa resta da correggere

### Priorità alta

**1. Throughput — mai misurato.** Tutto il lavoro fatto agisce sul numeratore di
`tempo = (K × √N) / throughput`. Il denominatore non lo conosciamo. RetiredCoder dichiara
**14,5 GH/s su una 4090**; se noi ne facciamo 3-5, lì c'è un **3-5×** che non ha niente a che
vedere con K. **Prossimo passo: leggere i GH/s dai log** (`[PERF]`, `[CUDA_PROFILE]`).

**2. Ripuntare il bersaglio.** Il #135 è morto. Prossimo attaccabile: **#140**, 14 BTC,
pubkey `031f6a332d3c5c4f2de2378c012f429cd109ba07d69690c6c701b6bb87860d6640`,
range `8000…000` … `ffff…fff`. **Non ripuntare prima di aver verificato il fix della distanza**:
a 140 bit il troncamento sarebbe ancora peggio.
Realismo: il #140 costa `5,66×` il #135 → **~9 anni su 200 GPU** con throughput da 4090 turbo.

### Priorità media — architetturali

**3. Tabelle tame riusabili (l'equivalente di `-tames`).** I tame dipendono **solo dal range**,
non dalla pubkey. Oggi il checkpoint salva una singola caccia legata a un target. È la leva che
spiega i «5 mesi» di RetiredCoder.

**4. DP store persistente.** Il vincolo a 135+ bit è **dove vivono i DP**, non quanti bit ha la
maschera. Con `dp=32` (il massimo di RCKangaroo) servirebbero ~4·10¹⁰ DP = **terabyte**: possibile
solo su disco. Con la tabella in VRAM, `dp=42` è obbligato. Dare ai DP uno store persistente fa
scendere il dp e sparire il ~20% di overhead residuo.
**Non abbassare `DP_MODULUS` verso 32 finché la tabella è in VRAM e viene azzerata.**

### Priorità bassa — noti, non urgenti

- **`MAX_HOPS` clamp**: nel percorso `DP_AUTO=1` / `use_cpu_hash_only` c'è un clamp a
  `MAX_HOPS` (8192 = 2^13) che darebbe un dp assurdamente basso. Non è il percorso di default
  (`config.txt` usa `DP_MODULUS=0`), ma è una mina.
- **Overflow dell'export DP**: oltre `DP_EXPORT_CAPACITY` (262.144) i DP in eccesso vengono
  scartati **in silenzio**. Il campo `d_dp_overflow_count` esiste in `GPUContext` ma **non è
  collegato a niente**. Latente con il sizing nuovo, non con un `DP_MODULUS` piccolo a mano.
- **`MAX_PROBES=64`**: oltre 64 sonde l'inserimento fallisce in silenzio (`return 0`). Misurato
  ~0,4% all'85% di riempimento. Con fill al 20% non morde.

### ⚠️ La 12.8 client/server

`LS_v12.8 multiclient` è **lo stesso solver della 11.8 più la rete** — non un successore, un ramo.
Ha gli **stessi identici bug** (verificato: `fingerprint`/`dist_lo`/`dist_hi`, `min_dp = 50.0`,
target #135).

**Prima di portarci le patch:** `DPExportEntry` è passata da **32 a 56 byte**. È esattamente la
struct che un client manderebbe al server. Se viaggia sul filo così com'è, **il protocollo è
cambiato**: un server patchato con un client non patchato non dà errore, legge byte disallineati e
li tratta come DP validi. **Corruzione silenziosa.**

Va guardato **come i DP passano sulla rete**: se sono serializzati campo per campo il problema non
si pone; se è un `send(&entry, sizeof(entry))` sì. Poi client e server vanno aggiornati insieme, e
converrebbe mettere la versione nell'handshake rifiutando le connessioni non allineate.

I file differiscono di qualche riga (`min_dp` è a riga 75 in 11.8, **80** in 12.8): le modifiche
vanno **riapplicate**, mai copiate file-su-file.

---

## 6. I 5 punti di Jeff — dove stanno

| # | Punto di Jeff | Stato |
|---|---|---|
| 1 | *"final verification step (recompute k·G) before accepting any candidate"* | **C'era già.** `verify_solution_kernel` (`kangaroo_kernels.cu`), chiamata su tutti i candidati. Nessun falso positivo è mai uscito come chiave. Il target è la pubkey del config |
| 2 | *"store full point coordinates or a 128+ bit hash, not truncated"* | **Fatto**, ma il problema vero era **la distanza**, non il fingerprint (§3) |
| 3 | *"explicitly tag which representative/branch each walk is on"* | **Fatto.** Orbita GLV in `d_solution[3]`, tipo + `inv_flag` + `kang_id` in `is_wild` |
| 4 | *"log the actual point data at each flagged collision and diff them"* | **Parziale.** Ora si loggano orbita, tipi, flag di inversione, id canguri e distanze piene. La X completa non è nella entry: servirebbe un buffer di debug dedicato |
| 5 | *"what is the size of our DP mask and how are table entries stored"* | **Risposto.** DP mask: era ~2^46 (auto), ora ~2^42. Entry: open addressing, linear probing, `MAX_PROBES=64`, 32 → **56 byte** |

Nota per il punto 4: la sua tripartizione — *hash collision / sign flip / endomorphism-orbit mixup* —
era la domanda giusta. La risposta misurata è: **hash collision ≈ mai** (schermata dal bucket hash),
**sign flip = i mirror merge W+/W−** (ora isolati e contati), **endomorphism mixup = risolto** dal
tag dell'orbita.

---

## 7. File modificati (18)

| Area | File |
|---|---|
| Fingerprint 128 bit + distanza 256 bit | `include/gpu_hash_table.h`, `include/gpu_context.h`, `include/cpu_hash_table.h`, `src/cpu_hash_table.cpp`, `kernels/kangaroo_hash.cu`, `kernels/kangaroo_init.cu`, `kernels/kangaroo_kernels.cu` |
| Record multipli di collisione | `include/gpu_hash_table.h`, `kernels/kangaroo_hash.cu`, `src/multi_gpu.cpp`, `main.cu` |
| Sizing DP + cap canguri | `src/main_helpers.cpp`, `main.cu` |
| Useless collision / re-seed / tag GLV | `main.cu`, `kernels/kangaroo_init.cu`, `include/kangaroo_init.h`, `include/kangaroo_hash.h` |
| Self-test + misura K | `kernels/tests.cu`, `include/tests.h`, `main.cu` |
| Versione + changelog | `include/version.h` *(nuovo)*, `main.cu`, `lightspeed.sh` |
| Vettore di test | `config_selftest_48.txt` *(nuovo)* |
| Checkpoint v2 | `src/checkpoint.cpp` |

**Desk check eseguito** (non è un compilatore, ma prende gli errori che un compilatore
rifiuterebbe): delimitatori bilanciati su tutti i file, `HashEntry` e `DPExportEntry` esattamente
56 byte come pretendono gli `static_assert`, zero residui degli identificatori vecchi, tutte e 16
le chiamate GLV con 7 argomenti.

---

## 8. Regola da non dimenticare

**La versione sta in `include/version.h` e va bumpata a ogni aggiornamento**, insieme alla riga di
changelog, nello stesso edit. `main.cu` la stampa e la scrive in `success.txt`; `lightspeed.sh` la
estrae con `grep`. **Mai** scriverla a mano da qualche altra parte, o le copie divergono.
