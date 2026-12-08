#include "blockchain.h"
#include <curl/curl.h>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>
#include <map>
#include <thread>
#include <mutex>
#include <atomic>
#include <chrono>
#include <functional>

// --------------------------------------------------------------------------
// API rotation: 3 Esplora-compatible endpoints (same REST format)
// Rotate after each address to distribute load and avoid rate limits
// --------------------------------------------------------------------------

static const char* API_BASES[] = {
    "https://mempool.space/api",
    "https://blockstream.info/api",
    "https://mempool.emzy.de/api"
};
static const int API_COUNT = 3;
static std::atomic<int> g_api_index{0};

// Get current API base and advance to next (round-robin)
static std::string api_next() {
    int idx = g_api_index.fetch_add(1) % API_COUNT;
    return API_BASES[idx];
}

// Get current API base without advancing
static std::string api_current() {
    return API_BASES[g_api_index.load() % API_COUNT];
}

// --------------------------------------------------------------------------
// cURL helpers
// --------------------------------------------------------------------------

static size_t write_callback(void* contents, size_t size, size_t nmemb, void* userp) {
    size_t total = size * nmemb;
    std::string* buf = static_cast<std::string*>(userp);
    buf->append(static_cast<char*>(contents), total);
    return total;
}

// http_get con handle CURL* riusabile (nullptr = crea e distruggi ogni volta)
// Retry automatico su 429 (rate limit): fino a 5 tentativi con backoff 2/4/8/16/32 sec
static bool http_get(const std::string& url, std::string& response,
                     CURL* reuse_handle = nullptr, long timeout_sec = 15) {
    CURL* curl = reuse_handle ? reuse_handle : curl_easy_init();
    if (!curl) return false;

    const int max_retries = 5;
    int delay_sec = 2;

    for (int attempt = 0; attempt <= max_retries; attempt++) {
        response.clear();
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, timeout_sec);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "Precision/1.0");
        curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_2_0);

        CURLcode res = curl_easy_perform(curl);
        long http_code = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);

        if (res == CURLE_OK && http_code == 200) {
            if (!reuse_handle) curl_easy_cleanup(curl);
            return true;
        }

        // Se 429 (rate limit), aspetta e riprova
        if (http_code == 429 && attempt < max_retries) {
            std::this_thread::sleep_for(std::chrono::seconds(delay_sec));
            delay_sec *= 2;  // backoff esponenziale
            continue;
        }

        // Altro errore: non riprovare
        break;
    }

    if (!reuse_handle) curl_easy_cleanup(curl);
    return false;
}

// --------------------------------------------------------------------------
// Minimal JSON value extraction (no external JSON lib needed)
// Finds "key": value in a flat JSON object and returns the value as string
// --------------------------------------------------------------------------

// Extract integer value for a given key from JSON string
static bool json_extract_int64(const std::string& json, const std::string& key, int64_t& out) {
    std::string pattern = "\"" + key + "\"";
    size_t pos = json.find(pattern);
    if (pos == std::string::npos) return false;

    pos += pattern.size();
    // Skip whitespace and colon
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == ':' || json[pos] == '\t'))
        pos++;

    if (pos >= json.size()) return false;

    // Read number (possibly negative)
    std::string num_str;
    if (json[pos] == '-') { num_str += '-'; pos++; }
    while (pos < json.size() && json[pos] >= '0' && json[pos] <= '9') {
        num_str += json[pos];
        pos++;
    }

    if (num_str.empty() || num_str == "-") return false;
    out = std::stoll(num_str);
    return true;
}

// Extract the "status" block's timestamp from a transaction JSON
// Returns 0 if not confirmed or not found
static int64_t extract_tx_timestamp(const std::string& tx_json) {
    // Look for "status":{...,"block_time":XXXX...}
    size_t status_pos = tx_json.find("\"status\"");
    if (status_pos == std::string::npos) return 0;

    // Find block_time after status
    size_t bt_pos = tx_json.find("\"block_time\"", status_pos);
    if (bt_pos == std::string::npos) return 0;

    bt_pos += strlen("\"block_time\"");
    while (bt_pos < tx_json.size() && (tx_json[bt_pos] == ' ' || tx_json[bt_pos] == ':'))
        bt_pos++;

    std::string num_str;
    while (bt_pos < tx_json.size() && tx_json[bt_pos] >= '0' && tx_json[bt_pos] <= '9') {
        num_str += tx_json[bt_pos];
        bt_pos++;
    }

    if (num_str.empty()) return 0;
    return std::stoll(num_str);
}

// --------------------------------------------------------------------------
// Public API
// --------------------------------------------------------------------------

void blockchain_init() {
    curl_global_init(CURL_GLOBAL_DEFAULT);
}

void blockchain_cleanup() {
    curl_global_cleanup();
}

std::string blockchain_api_base() {
    return api_current();
}

std::string satoshi_to_btc(int64_t satoshi) {
    bool negative = (satoshi < 0);
    uint64_t abs_val = negative ? (uint64_t)(-satoshi) : (uint64_t)satoshi;
    uint64_t btc_part = abs_val / 100000000ULL;
    uint64_t sat_part = abs_val % 100000000ULL;
    char buf[64];
    if (negative)
        sprintf(buf, "-%llu.%08llu", (unsigned long long)btc_part, (unsigned long long)sat_part);
    else
        sprintf(buf, "%llu.%08llu", (unsigned long long)btc_part, (unsigned long long)sat_part);
    return std::string(buf);
}

// Format a unix timestamp to "HH-MM // GG-MM-AAAA"
static std::string format_timestamp(int64_t timestamp) {
    if (timestamp <= 0) return "";
    time_t t = (time_t)timestamp;
    struct tm tm_info;
    gmtime_r(&t, &tm_info);
    char buf[64];
    sprintf(buf, "%02d-%02d // %02d-%02d-%04d",
            tm_info.tm_hour, tm_info.tm_min,
            tm_info.tm_mday, tm_info.tm_mon + 1,
            tm_info.tm_year + 1900);
    return std::string(buf);
}

// Extract the last "txid" from a JSON array of transactions
// Blockstream returns txs as [{...,"txid":"abc",...}, ...]
static std::string extract_last_txid(const std::string& json) {
    // Find the last occurrence of "txid"
    std::string key = "\"txid\"";
    size_t pos = 0;
    size_t last_pos = std::string::npos;
    while ((pos = json.find(key, pos)) != std::string::npos) {
        last_pos = pos;
        pos += key.size();
    }
    if (last_pos == std::string::npos) return "";

    // Extract the value: "txid":"<hex>"
    size_t val_start = last_pos + key.size();
    while (val_start < json.size() && (json[val_start] == ':' || json[val_start] == ' ' || json[val_start] == '"'))
        val_start++;
    // Now val_start points to the first char of txid hex
    // But we may have skipped past the opening quote; back up if needed
    // Actually let's find the quote pair properly
    size_t q1 = json.find('"', last_pos + key.size() + 1); // skip ":"
    if (q1 == std::string::npos) return "";
    size_t q2 = json.find('"', q1 + 1);
    if (q2 == std::string::npos) return "";
    return json.substr(q1 + 1, q2 - q1 - 1);
}

// Extract the last transaction's block_time from a JSON array
static int64_t extract_last_tx_timestamp(const std::string& json) {
    // Find the last "block_time" in the response
    std::string key = "\"block_time\"";
    size_t pos = 0;
    size_t last_pos = std::string::npos;
    while ((pos = json.find(key, pos)) != std::string::npos) {
        last_pos = pos;
        pos += key.size();
    }
    if (last_pos == std::string::npos) return 0;

    size_t bt_pos = last_pos + key.size();
    while (bt_pos < json.size() && (json[bt_pos] == ' ' || json[bt_pos] == ':'))
        bt_pos++;

    std::string num_str;
    while (bt_pos < json.size() && json[bt_pos] >= '0' && json[bt_pos] <= '9') {
        num_str += json[bt_pos];
        bt_pos++;
    }
    if (num_str.empty()) return 0;
    return std::stoll(num_str);
}

// Count how many "txid" entries are in a JSON response
static int count_txids(const std::string& json) {
    int count = 0;
    size_t pos = 0;
    std::string key = "\"txid\"";
    while ((pos = json.find(key, pos)) != std::string::npos) {
        count++;
        pos += key.size();
    }
    return count;
}

// Implementazione interna con supporto CURL handle riusabile
static BlockchainInfo query_address_info_impl(const std::string& address, CURL* curl_handle) {
    BlockchainInfo info;
    info.total_receive = 0;
    info.total_send = 0;
    info.total_fund = 0;
    info.date_last_tx = "";
    info.date_first_tx = "";
    info.success = false;

    if (address.empty()) return info;

    // 1. Query address stats (API rotation)
    std::string api_base = api_next();
    std::string url = api_base + "/address/" + address;
    std::string response;

    if (!http_get(url, response, curl_handle)) return info;

    // Find chain_stats section
    size_t cs_pos = response.find("\"chain_stats\"");
    if (cs_pos == std::string::npos) return info;

    size_t brace_start = response.find('{', cs_pos);
    if (brace_start == std::string::npos) return info;
    size_t brace_end = response.find('}', brace_start);
    if (brace_end == std::string::npos) return info;

    std::string chain_stats = response.substr(brace_start, brace_end - brace_start + 1);

    int64_t funded_sum = 0, spent_sum = 0;
    json_extract_int64(chain_stats, "funded_txo_sum", funded_sum);
    json_extract_int64(chain_stats, "spent_txo_sum", spent_sum);

    info.total_receive = funded_sum;
    info.total_send = spent_sum;
    info.total_fund = funded_sum - spent_sum;
    info.success = true;

    // Get tx_count to know if we need pagination
    int64_t tx_count = 0;
    json_extract_int64(chain_stats, "tx_count", tx_count);

    if (tx_count == 0) return info;

    // 2. Query transactions (most recent first, 25 per page)
    std::string tx_url = api_base + "/address/" + address + "/txs";
    std::string tx_response;

    std::this_thread::sleep_for(std::chrono::milliseconds(50));

    if (!http_get(tx_url, tx_response, curl_handle) || tx_response.size() <= 2)
        return info;

    // Last TX = first block_time in first page (most recent)
    int64_t last_timestamp = extract_tx_timestamp(tx_response);
    info.date_last_tx = format_timestamp(last_timestamp);

    // First TX: if all txs fit in one page (<=25), take the last block_time
    // Otherwise skip pagination for addresses with >25 TX (too slow)
    int page_count = count_txids(tx_response);

    if (page_count < 25) {
        // All txs in one page — last entry is the oldest
        int64_t first_timestamp = extract_last_tx_timestamp(tx_response);
        info.date_first_tx = format_timestamp(first_timestamp);
    } else {
        // >25 TX: skip expensive pagination, leave first_tx empty
        info.date_first_tx = "";
    }

    return info;
}

BlockchainInfo query_address_info(const std::string& address) {
    return query_address_info_impl(address, nullptr);
}

// --------------------------------------------------------------------------
// Batch query con thread pool
// --------------------------------------------------------------------------

void query_address_info_batch(
    const std::vector<std::string>& addresses,
    std::vector<BlockchainInfo>& results,
    int num_threads,
    std::function<void(int, int)> progress_cb)
{
    int total = (int)addresses.size();
    results.resize(total);

    if (total == 0) return;
    if (num_threads < 1) num_threads = 1;
    if (num_threads > total) num_threads = total;

    std::atomic<int> next_index(0);
    std::atomic<int> completed(0);
    std::mutex progress_mtx;

    auto worker = [&]() {
        // Ogni thread ha il proprio handle CURL (connection reuse)
        CURL* curl = curl_easy_init();
        if (!curl) return;

        while (true) {
            int idx = next_index.fetch_add(1);
            if (idx >= total) break;

            results[idx] = query_address_info_impl(addresses[idx], curl);

            int done = completed.fetch_add(1) + 1;
            if (progress_cb) {
                std::lock_guard<std::mutex> lock(progress_mtx);
                progress_cb(done, total);
            }
        }

        curl_easy_cleanup(curl);
    };

    std::vector<std::thread> threads;
    threads.reserve(num_threads);
    for (int t = 0; t < num_threads; t++)
        threads.emplace_back(worker);

    for (auto& th : threads)
        th.join();
}

// --------------------------------------------------------------------------
// Batch multiaddr query — blockchain.info/multiaddr (100 addr per call)
// --------------------------------------------------------------------------

// Forward declaration (implementazione più avanti nel file)
static std::string json_extract_string(const std::string& json, const std::string& key, size_t start_pos);

// Parsa la risposta di blockchain.info/multiaddr e restituisce map addr→info
static std::map<std::string,BlockchainInfo> parse_multiaddr_response(const std::string& json) {
    std::map<std::string,BlockchainInfo> out;

    // Trova array "addresses"
    size_t arr = json.find("\"addresses\"");
    if (arr == std::string::npos) return out;
    size_t bracket = json.find('[', arr);
    if (bracket == std::string::npos) return out;

    size_t pos = bracket + 1;
    while (pos < json.size()) {
        size_t obj_start = json.find('{', pos);
        if (obj_start == std::string::npos) break;
        size_t obj_end = json.find('}', obj_start);
        if (obj_end == std::string::npos) break;

        std::string obj = json.substr(obj_start, obj_end - obj_start + 1);

        std::string addr = json_extract_string(obj, "address", 0);
        if (!addr.empty()) {
            BlockchainInfo info;
            info.success = true;
            json_extract_int64(obj, "final_balance",  info.total_fund);
            json_extract_int64(obj, "total_received", info.total_receive);
            json_extract_int64(obj, "total_sent",     info.total_send);
            // date_first_tx / date_last_tx lasciate vuote (fase 2 futura)
            out[addr] = info;
        }

        pos = obj_end + 1;
        if (pos < json.size() && json[pos] == ']') break;
    }
    return out;
}

void query_multiaddr_batch(
    const std::vector<std::string>& addresses,
    std::vector<BlockchainInfo>& results,
    int batch_size,
    int num_threads,
    std::function<void(int,int)> progress_cb)
{
    int total = (int)addresses.size();
    results.assign(total, BlockchainInfo{0,0,0,"","",false});
    if (total == 0) return;

    // Suddividi in batch
    std::vector<std::pair<int,int>> batches;
    for (int i = 0; i < total; i += batch_size)
        batches.push_back({i, std::min(i + batch_size, total)});

    int nb = (int)batches.size();
    if (num_threads > nb) num_threads = nb;
    if (num_threads < 1)  num_threads = 1;

    std::atomic<int> next_batch(0);
    std::atomic<int> completed(0);
    std::mutex progress_mtx;

    auto worker = [&]() {
        CURL* curl = curl_easy_init();
        if (!curl) return;

        while (true) {
            int bi = next_batch.fetch_add(1);
            if (bi >= nb) break;

            int from = batches[bi].first;
            int to   = batches[bi].second;

            // Costruisci URL: addr1|addr2|...|addrN
            std::string url = "https://blockchain.info/multiaddr?active=";
            for (int i = from; i < to; i++) {
                if (i > from) url += '|';
                url += addresses[i];
            }
            url += "&n=0";

            std::string response;
            if (http_get(url, response, curl, 30)) {
                auto mp = parse_multiaddr_response(response);
                for (int i = from; i < to; i++) {
                    auto it = mp.find(addresses[i]);
                    if (it != mp.end()) results[i] = it->second;
                }
            }

            int chunk = to - from;
            int done = completed.fetch_add(chunk) + chunk;
            if (progress_cb) {
                std::lock_guard<std::mutex> lock(progress_mtx);
                progress_cb(done, total);
            }
        }

        curl_easy_cleanup(curl);
    };

    std::vector<std::thread> threads;
    threads.reserve(num_threads);
    for (int t = 0; t < num_threads; t++)
        threads.emplace_back(worker);
    for (auto& th : threads)
        th.join();
}

// --------------------------------------------------------------------------
// Outgoing transactions via blockchain.info/rawaddr
// --------------------------------------------------------------------------

// Estrae un valore stringa JSON per una chiave (prima occorrenza dopo pos)
static std::string json_extract_string(const std::string& json, const std::string& key, size_t start_pos = 0) {
    std::string pattern = "\"" + key + "\"";
    size_t pos = json.find(pattern, start_pos);
    if (pos == std::string::npos) return "";
    pos += pattern.size();
    // Skip : e spazi
    while (pos < json.size() && (json[pos] == ':' || json[pos] == ' ' || json[pos] == '\t'))
        pos++;
    if (pos >= json.size() || json[pos] != '"') return "";
    pos++; // skip opening "
    size_t end = json.find('"', pos);
    if (end == std::string::npos) return "";
    return json.substr(pos, end - pos);
}

// Estrae un valore intero JSON per una chiave (prima occorrenza dopo pos)
static bool json_extract_int64_at(const std::string& json, const std::string& key, int64_t& out, size_t start_pos = 0) {
    std::string pattern = "\"" + key + "\"";
    size_t pos = json.find(pattern, start_pos);
    if (pos == std::string::npos) return false;
    pos += pattern.size();
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == ':' || json[pos] == '\t'))
        pos++;
    if (pos >= json.size()) return false;
    std::string num_str;
    if (json[pos] == '-') { num_str += '-'; pos++; }
    while (pos < json.size() && json[pos] >= '0' && json[pos] <= '9') {
        num_str += json[pos];
        pos++;
    }
    if (num_str.empty() || num_str == "-") return false;
    out = std::stoll(num_str);
    return true;
}

// Parsing di un singolo oggetto tx dal JSON mempool.space
// Cerca le occorrenze di scriptpubkey_address negli input (vin[].prevout)
// e negli output (vout[]) per determinare tx outgoing e destinatari
static void parse_mempool_tx(const std::string& tx_json, const std::string& address,
                              std::vector<OutgoingTx>& result) {
    // Estrai txid
    std::string txid = json_extract_string(tx_json, "txid");
    if (txid.empty()) return;

    // Controlla se l'indirizzo compare in un vin[].prevout.scriptpubkey_address
    bool is_outgoing = false;
    {
        size_t search_pos = 0;
        while (true) {
            size_t vin_pos = tx_json.find("\"prevout\"", search_pos);
            if (vin_pos == std::string::npos) break;
            // Cerca scriptpubkey_address nel prevout (entro 800 chars)
            size_t addr_pos = tx_json.find("\"scriptpubkey_address\"", vin_pos);
            if (addr_pos != std::string::npos && addr_pos - vin_pos < 800) {
                std::string input_addr = json_extract_string(tx_json, "scriptpubkey_address", addr_pos - 1);
                if (input_addr == address) {
                    is_outgoing = true;
                    break;
                }
            }
            search_pos = vin_pos + 9;
        }
    }

    if (!is_outgoing) return;

    // Estrai status.block_time per la data
    int64_t block_time = 0;
    size_t status_pos = tx_json.find("\"status\"");
    if (status_pos != std::string::npos)
        json_extract_int64_at(tx_json, "block_time", block_time, status_pos);
    std::string date_str = format_timestamp(block_time);

    // Estrai output (vout[]) - cerca nella sezione "vout"
    size_t vout_pos = tx_json.find("\"vout\"");
    if (vout_pos == std::string::npos) return;

    size_t opos = vout_pos;
    while (true) {
        size_t addr_pos = tx_json.find("\"scriptpubkey_address\"", opos);
        if (addr_pos == std::string::npos) break;

        std::string dest = json_extract_string(tx_json, "scriptpubkey_address", addr_pos - 1);

        // Trova il blocco {} che contiene questo output per estrarre value
        int64_t val = 0;
        size_t brace_start = tx_json.rfind('{', addr_pos);
        if (brace_start != std::string::npos) {
            size_t brace_end = tx_json.find('}', addr_pos);
            if (brace_end != std::string::npos) {
                std::string entry = tx_json.substr(brace_start, brace_end - brace_start + 1);
                json_extract_int64_at(entry, "value", val);
            }
        }

        if (!dest.empty()) {
            OutgoingTx otx;
            otx.txid = txid;
            otx.date = date_str;
            otx.value = val;
            otx.dest_addr = dest;
            result.push_back(otx);
        }

        opos = addr_pos + 21;
    }
}

std::vector<OutgoingTx> query_outgoing_txs(const std::string& address, CURL* curl) {
    std::vector<OutgoingTx> result;
    if (address.empty()) return result;

    bool own_handle = (curl == nullptr);
    if (own_handle) curl = curl_easy_init();
    if (!curl) return result;

    // API rotation con paginazione automatica
    std::string api_base = api_next();
    std::string last_txid;
    int max_pages = 40;  // max 40 pagine x 25 tx = 1000 tx

    for (int page = 0; page < max_pages; page++) {
        std::string url = api_base + "/address/" + address + "/txs";
        if (!last_txid.empty())
            url += "/chain/" + last_txid;

        std::string response;
        if (!http_get(url, response, curl, 30)) break;
        if (response.size() < 5 || response[0] != '[') break;

        // Trova i range delle TX top-level con parsing depth-aware.
        // La risposta è un array JSON: [{TX0},{TX1},...].
        // Ogni TX è un oggetto a depth 2 (depth 1 = array esterno).
        // NON usiamo find("{\"txid\"") perché i vin[] contengono anch'essi
        // {"txid":"prev_txid",...} e verrebbero scambiati per TX top-level.
        std::vector<std::pair<size_t,size_t>> tx_ranges;
        {
            int    depth  = 0;
            bool   in_str = false;
            bool   esc    = false;
            size_t tx_s   = 0;

            for (size_t i = 0; i < response.size(); i++) {
                char c = response[i];
                if (esc)              { esc = false; continue; }
                if (c == '\\' && in_str) { esc = true;  continue; }
                if (c == '"')         { in_str = !in_str; continue; }
                if (in_str)           continue;

                if (c == '{' || c == '[') {
                    depth++;
                    if (c == '{' && depth == 2) tx_s = i;   // inizio TX
                } else if (c == '}' || c == ']') {
                    if (c == '}' && depth == 2)              // fine TX
                        tx_ranges.push_back({tx_s, i - tx_s + 1});
                    depth--;
                }
            }
        }

        if (tx_ranges.empty()) break;

        for (const auto& [ts, tl] : tx_ranges) {
            std::string tx_json = response.substr(ts, tl);
            parse_mempool_tx(tx_json, address, result);
        }

        // Salva ultimo txid (quello del vero ultimo TX) per paginazione
        {
            const auto& [ts, tl] = tx_ranges.back();
            last_txid = json_extract_string(response.substr(ts, tl), "txid");
        }

        // Se meno di 25 tx, non c'e' altra pagina
        if (tx_ranges.size() < 25) break;

        std::this_thread::sleep_for(std::chrono::milliseconds(300));
    }

    if (own_handle) curl_easy_cleanup(curl);
    return result;
}

// --------------------------------------------------------------------------
// Query raw transaction hex from mempool.space
// --------------------------------------------------------------------------
std::string query_rawtx_hex(const std::string& txid, CURL* curl) {
    if (txid.empty()) return "";

    bool own_handle = (curl == nullptr);
    if (own_handle) curl = curl_easy_init();
    if (!curl) return "";

    std::string url = api_current() + "/tx/" + txid + "/hex";
    std::string response;

    bool ok = http_get(url, response, curl, 30);

    if (own_handle) curl_easy_cleanup(curl);

    if (!ok || response.empty()) return "";

    // Rimuovi whitespace/newline dalla response
    while (!response.empty() && (response.back() == '\n' || response.back() == '\r' || response.back() == ' '))
        response.pop_back();

    return response;
}
