# LIGHTSPEED — copia definitiva (v11.26)

Una sola cartella, autosufficiente: solver GPU standalone **e** modalità client/server.
**Si può spostare o copiare ovunque**: nessun percorso assoluto nei sorgenti, nel Makefile
o nei launcher. Basta che la macchina abbia driver NVIDIA (per il client) e, per
ricompilare, CUDA toolkit + `libsecp256k1-dev` + `g++`.

## Uso rapido

```bash
./lightspeed config/config_selftest_48.txt        # standalone: deve trovare db22d0e56040
./lightspeed-server config/server_config.txt      # server (solo g++, niente CUDA)
./lightspeed config/client_config.txt             # client: SERVER_ADDRESS=host:porta nel file
```

Al primo avvio i launcher compilano da soli se manca il binario. `make everything` compila
tutto (client + server + launcher). `make clean` non tocca i launcher.
I percorsi di config possono essere relativi alla cartella o al posto da cui lanci.
Risultati: `success.txt` (client / standalone) e `success_server.txt` (server), nella cartella.

## Cosa c'è

| Percorso | Contenuto |
|---|---|
| `main.cu`, `src/`, `include/`, `kernels/` | solver (client). `include/version.h` = versione + changelog |
| `server/`, `src/net_*.cpp`, `src/server_*.cpp` | server e protocollo di rete |
| `config/` | config di esempio: self-test 48 bit, server, client |
| `lightspeed`, `lightspeed-server` | launcher (copie generate da `*.sh` dal Makefile) |
| `archivio/` | storia: campagna del punto 7, misure, log, binari di esperimento, vecchi backup, note |

## Client/server, in breve

* Il **server** possiede range, chiave pubblica, `DP_MODULUS`, tabella salti (stesso seme per
  tutti) e `MAX_HOPS`; riceve i DP, trova le collisioni tame/wild, risolve e verifica la chiave
  (k·G = chiave pubblica) e dice a tutti i client di fermarsi.
* Il **client** ha solo `SERVER_ADDRESS=host:porta` e le impostazioni locali (`TAME_SEEDS`,
  `WILD_KANGAROOS`, `BLOCK_SIZE`…). Ogni client sfasa il proprio reticolo di partenza
  di `client_id/1024` di passo, così due client non partono mai dallo stesso punto.
* Client e server devono avere **la stessa versione** (l'handshake rifiuta versioni diverse).
* Se un client risolve da solo, la chiave va al server, che la verifica prima di trasmetterla.
* **Vincolo del buffer DP**: 262144 DP per GPU per round. Scegli `DP_MODULUS` ≥
  (canguri × `MAX_HOPS`) / 100000, altrimenti i DP in eccesso si perdono (compare `[DP_OVERFLOW]`).
* Il server salva un checkpoint (`CHECKPOINT_INTERVAL` secondi) in `lightspeed_server.ckpt`
  nella sua cartella e lo ricarica al riavvio. Firewall: aprire la porta `SERVER_PORT` (19800).

## Test di accettazione (eseguiti su btc il 19/09/2026)

1. Standalone 48 bit → chiave `db22d0e56040` ✔
2. Server + 1 client su localhost → il server risolve, verifica, il client esce con codice 0 ✔
3. Server + 2 client → entrambi ricevono la chiave e si fermano; il server termina da solo ✔

Per rifarli: `config/server_selftest_48.txt` + `config/client_selftest_48.txt`.

## Non ancora verificato

* Nessuna prova con client su **macchine diverse** (solo localhost) né con più GPU per client.
* Nessuna prova su un range grande (≥ 60 bit) in modalità di rete: throughput di rete e
  dimensionamento di `DP_MODULUS` reale sono da misurare.
* Un client che perde il server prova a riconnettersi 20 volte (backoff fino a 60 s), poi esce.
