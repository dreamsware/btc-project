#pragma once
#include <string>
#include <vector>
#include <cstdint>
#include <functional>

// Forward declaration per evitare #include <curl/curl.h> nell'header
typedef void CURL;

// Risultato query blockchain per un indirizzo
struct BlockchainInfo {
    int64_t  total_receive;   // Totale ricevuto in satoshi
    int64_t  total_send;      // Totale inviato in satoshi
    int64_t  total_fund;      // Saldo = receive - send (satoshi)
    std::string date_last_tx;  // Data ultima transazione (HH-MM // GG-MM-AAAA)
    std::string date_first_tx; // Data prima transazione (HH-MM // GG-MM-AAAA)
    bool     success;          // Query riuscita?
};

// Query Blockstream API per ottenere info di un indirizzo Bitcoin
// Supporta P2PKH (1...), P2SH (3...), Bech32 (bc1...)
BlockchainInfo query_address_info(const std::string& address);

// Query batch parallela: processa N indirizzi con thread pool (blockstream, 1 per addr)
// progress_cb viene chiamata ad ogni indirizzo completato con (completati, totale)
void query_address_info_batch(
    const std::vector<std::string>& addresses,
    std::vector<BlockchainInfo>& results,
    int num_threads = 8,
    std::function<void(int, int)> progress_cb = nullptr);

// Query batch multiaddr: blockchain.info/multiaddr, batch_size addr per call
// Molto più veloce di query_address_info_batch per grandi liste.
// date_first_tx / date_last_tx vengono lasciate vuote.
void query_multiaddr_batch(
    const std::vector<std::string>& addresses,
    std::vector<BlockchainInfo>& results,
    int batch_size  = 100,
    int num_threads = 20,
    std::function<void(int, int)> progress_cb = nullptr);

// Formatta satoshi in BTC string (es. "0.00100000")
std::string satoshi_to_btc(int64_t satoshi);

// Struttura per transazione outgoing
struct OutgoingTx {
    std::string txid;
    std::string date;       // "HH-MM // GG-MM-AAAA"
    int64_t     value;      // satoshi
    std::string dest_addr;  // indirizzo destinatario
};

// Query blockchain.info per ottenere le transazioni outgoing di un indirizzo
// Restituisce un vettore di OutgoingTx (una entry per ogni output di ogni tx in uscita)
std::vector<OutgoingTx> query_outgoing_txs(const std::string& address, CURL* curl = nullptr);

// Scarica raw transaction hex da blockchain.info/rawtx/{txid}?format=hex
std::string query_rawtx_hex(const std::string& txid, CURL* curl = nullptr);

// Inizializza il modulo (chiama una volta prima dell'uso)
void blockchain_init();

// Cleanup il modulo (chiama alla fine)
void blockchain_cleanup();

// Get current Esplora API base URL (for external modules that need direct API calls)
std::string blockchain_api_base();
