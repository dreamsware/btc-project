---
name: rt-qrcode-non-generabile
description: "Il QR-Code dei Registratori Telematici non è generabile da P.IVA+matricola — contiene un UUID v4 casuale assegnato dall'AE"
metadata: 
  node_type: memory
  type: project
  originSessionId: 01623f9a-8e59-4915-9dc1-140c5b535f20
  modified: 2026-09-05T00:43:50.994Z
---

Willy installa e attiva Registratori Telematici. Ricorre il problema di non poter apporre il
QR-Code al momento dell'installazione (niente stampante dal cliente, cliente senza accesso
all'area riservata, commercialisti che mandano il file "in settimana" → finestra di rischio
sanzione).

**Verificato il 05/09/2026 decodificando un'etichetta reale:** il QR contiene

    https://ivaservizi.agenziaentrate.gov.it/ser/mobile/fiscalizzazione/v1/stato/<uuid>?seed=<n>

dove `<uuid>` è un **UUID versione 4, cioè casuale**, assegnato server-side dall'Agenzia.
ECC del simbolo: livello L. **Non è derivabile da partita IVA né da matricola: non esiste
alcun algoritmo, la generazione locale è impossibile.** Non è una limitazione di conoscenza,
è una proprietà del dato.

**L'RT non vede mai l'UUID, né in andata né in ritorno.** Verificato messaggio per messaggio su
`CorrispettiviMessaggiTypes_v1.3.xsd` — tutto ciò che ADE risponde al dispositivo:

| Fase | Risposta | Campi |
|---|---|---|
| Censimento | `EsitoRichiestaCertificatoDispositivo` | IdOperazione, Certificato, Errori, Signature |
| Attivazione | `EsitoOperazione` | IdOperazione, Errori, Signature |
| Chiusura / invio corrispettivi | `EsitoOperazione` | IdOperazione, Errori, Signature |
| Evento | `EsitoOperazione` | idem |
| Allineamento stato | `EsitoOperazioneAttributo` | IdOperazione, Richiesta, StatoDisp, DataStatoDisp, Descrizione, Errori |
| Messaggi push da ADE | `EsitoListaMessaggi` | IdOperazione, DataAcquisizione, Messaggio(Codice, Descrizione, Tipologia, DataAttuazione) |

Grep su tutti i documenti correnti: `CorrispettiviTypes.xsd` e `CorrispettiviMessaggiTypes_v1.3.xsd`
→ uuid/qr/url solo nei namespace; yaml dispositivi → nessuna occorrenza; **Specifiche RT v11.2
(62 pagine) → "uuid": 0, "guid": 0, "fiscalizzazione": 0**.

Prova architetturale, §5.1 v11.2: il recupero del QRcode sta **solo** nel ramo (a) *"soggetto
persona fisica che si autentica al sito in qualità di esercente… permette l'accesso al fine di
recuperare il QRcode per ciascun dispositivo in suo possesso"*. I rami (b) censimento,
(c) attivazione, (d) trasmissione sono gli unici richiamabili dal dispositivo e **non lo toccano**.
Il codice stampato sullo Z è l'`IdOperazione`, protocollo della singola trasmissione, diverso a
ogni chiusura: nessun legame con l'UUID.

Altri vicoli ciechi, non riprovarli:
- **Delega F&C**: conferibile solo agli intermediari abilitati ex art. 3 c.3 DPR 322/98.
  Un tecnico RT non può esserne destinatario, e comunque Willy non la vuole.

Restano due margini mai chiusi, se il tema torna:
- `Descrizione` in `Messaggio` è testo libero 500 char, quindi *fisicamente* potrebbe
  trasportare qualsiasi stringa — ma la Tipologia ammette solo ANOMALIA / COMUNICAZIONE /
  ANOMALIA BLOCCANTE: è il canale avvisi, non un veicolo per il QR.
- Non è mai stato ispezionato un **certificato dispositivo realmente emesso**. Da documentazione
  il CN contiene la matricola ("identificativo univoco del dispositivo attribuito dal gestore o
  produttore"), non un UUID. Se Willy riesce a estrarne uno da un RT, dumpare subject/CN/serial
  ed estensioni chiude anche quello.

Uniche vie d'uscita reali:
1. **Il cliente scarica da sé con il proprio SPID/CIE**, sul posto, guidato da Willy —
   Corrispettivi → Gestore ed Esercente → Ricerca dispositivo → matricola → Scarica QR Code.
   Fix di processo: chiedere lo SPID nel messaggio di conferma appuntamento, insieme a
   P.IVA e data di messa in servizio.
2. **API gestionali** (image/jpeg) — richiede comunque credenziali gestore. Endpoint attuali
   secondo la v11.2, **non** `api.ivaservizi…` dello yaml 2016:
   - dispositivi: `https://apid-ivaservizi.agenziaentrate.gov.it/v1/dispositivi/`
   - gestionali:  `https://apig-ivaservizi.agenziaentrate.gov.it/apig/v1/gestori/`
   - QR: `https://apig-ivaservizi.agenziaentrate.gov.it/apig/v1/gestori/me/dispositivi/{matricola}/info/qrcode/`
3. **Ristampa da etichetta esistente**: `C:\Users\fabio\Desktop\RT_QR\rt_qr_label.py`
   decodifica la foto di un'etichetta rovinata e rigenera il QR pulito 35 mm @300 dpi
   (round-trip verificato, payload identico). Serve solo per etichette **già emesse**.

**Why:** ha già speso tempo su questa domanda; senza questa nota la prima reazione sarebbe
ricercare un algoritmo di codifica che non esiste.

**How to apply:** se ritorna il tema, partire dal fatto che l'UUID è casuale e passare
direttamente alle tre vie d'uscita. Consiglio operativo dato: **fotografare ogni etichetta
prima di applicarla** e archiviarla per matricola, così ogni ristampa futura non passa più
dal portale.
