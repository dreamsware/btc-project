#include <cuda_runtime.h>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>
#include <map>
#include <chrono>
#include <fstream>
#include <sstream>
#include <sys/stat.h>

#include "include/types.h"
#include "include/ecc.cuh"
#include "include/sha256.cuh"
#include "include/ripemd160.cuh"
#include "include/hash_utils.cuh"
#include "include/input_parser.h"
#include "include/address_gen.h"
#include "include/blockchain.h"
#include "include/gpu_process.h"
#include "include/xls_writer.h"

// =============================================================================
// GPU Batch Kernel: derive pubkey + hash160 (compressed & uncompressed) + sha256
// =============================================================================

__global__ void batch_derive_kernel(
    const uint256_t* __restrict__ d_privkeys,
    KeyDerivationResult* __restrict__ d_results,
    int count)
{
    int idx = blockIdx.x * blockDim.x + threadIdx.x;
    if (idx >= count) return;

    uint256_t privkey = d_privkeys[idx];

    Point_Jacobian J = scalar_mult(privkey, d_G);
    Point_Affine aff = point_to_affine(J);

    d_results[idx].privkey = privkey;
    d_results[idx].pubkey = aff;

    serialize_compressed_pubkey(aff, d_results[idx].pubkey_compressed);
    serialize_uncompressed_pubkey(aff, d_results[idx].pubkey_uncompressed);

    hash160_compressed_full(d_results[idx].pubkey_compressed,
                            d_results[idx].hash160,
                            d_results[idx].sha256_compressed);

    hash160_uncompressed(d_results[idx].pubkey_uncompressed,
                         d_results[idx].hash160_uncompressed);
}

// =============================================================================
// GPU batch derivation — callable from TUI (non-static, declared in gpu_process.h)
// =============================================================================

bool gpu_process_privkeys(
    const std::vector<ParsedKey>& keys,
    std::vector<AddressSet>& results,
    std::function<void(int,int)> progress_cb)
{
    size_t total = keys.size();
    if (total == 0) return false;

    int device_count = 0;
    cudaGetDeviceCount(&device_count);
    if (device_count == 0) return false;

    cudaSetDevice(0);

    const int BATCH_SIZE = 1024;
    size_t num_batches = (total + BATCH_SIZE - 1) / BATCH_SIZE;

    uint256_t* d_privkeys;
    KeyDerivationResult* d_results;
    cudaMalloc(&d_privkeys, BATCH_SIZE * sizeof(uint256_t));
    cudaMalloc(&d_results, BATCH_SIZE * sizeof(KeyDerivationResult));

    std::vector<KeyDerivationResult> h_results(BATCH_SIZE);
    results.resize(total);

    size_t processed = 0;
    bool ok = true;

    for (size_t batch = 0; batch < num_batches; batch++) {
        size_t batch_start = batch * BATCH_SIZE;
        size_t batch_count = std::min((size_t)BATCH_SIZE, total - batch_start);

        std::vector<uint256_t> h_privkeys(batch_count);
        for (size_t i = 0; i < batch_count; i++)
            h_privkeys[i] = keys[batch_start + i].privkey;

        cudaMemcpy(d_privkeys, h_privkeys.data(), batch_count * sizeof(uint256_t), cudaMemcpyHostToDevice);

        int threads = 256;
        int blocks = ((int)batch_count + threads - 1) / threads;
        batch_derive_kernel<<<blocks, threads>>>(d_privkeys, d_results, (int)batch_count);
        cudaDeviceSynchronize();

        cudaError_t err = cudaGetLastError();
        if (err != cudaSuccess) {
            ok = false;
            break;
        }

        cudaMemcpy(h_results.data(), d_results, batch_count * sizeof(KeyDerivationResult), cudaMemcpyDeviceToHost);

        for (size_t i = 0; i < batch_count; i++)
            results[processed + i] = generate_addresses(h_results[i], keys[batch_start + i].privkey);

        processed += batch_count;

        if (progress_cb)
            progress_cb((int)processed, (int)total);
    }

    cudaFree(d_privkeys);
    cudaFree(d_results);

    results.resize(processed);
    return ok;
}

// =============================================================================
// Excel XML helpers
// =============================================================================

static const char* XLS_HEADER =
    "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
    "<?mso-application progid=\"Excel.Sheet\"?>\n"
    "<Workbook xmlns=\"urn:schemas-microsoft-com:office:spreadsheet\"\n"
    " xmlns:ss=\"urn:schemas-microsoft-com:office:spreadsheet\">\n"
    " <Styles>\n"
    "  <Style ss:ID=\"Default\"><Font ss:FontName=\"Calibri\" ss:Size=\"10\"/></Style>\n"
    "  <Style ss:ID=\"hdrYellow\">\n"
    "   <Font ss:FontName=\"Calibri\" ss:Size=\"10\" ss:Bold=\"1\" ss:Color=\"#000000\"/>\n"
    "   <Interior ss:Color=\"#FFFF00\" ss:Pattern=\"Solid\"/>\n"
    "   <Borders>\n"
    "    <Border ss:Position=\"Bottom\" ss:LineStyle=\"Continuous\" ss:Weight=\"1\"/>\n"
    "    <Border ss:Position=\"Right\" ss:LineStyle=\"Continuous\" ss:Weight=\"1\"/>\n"
    "   </Borders>\n"
    "  </Style>\n"
    "  <Style ss:ID=\"hdrGreen\">\n"
    "   <Font ss:FontName=\"Calibri\" ss:Size=\"10\" ss:Bold=\"1\" ss:Color=\"#000000\"/>\n"
    "   <Interior ss:Color=\"#00FF00\" ss:Pattern=\"Solid\"/>\n"
    "   <Borders>\n"
    "    <Border ss:Position=\"Bottom\" ss:LineStyle=\"Continuous\" ss:Weight=\"1\"/>\n"
    "    <Border ss:Position=\"Right\" ss:LineStyle=\"Continuous\" ss:Weight=\"1\"/>\n"
    "   </Borders>\n"
    "  </Style>\n"
    "  <Style ss:ID=\"separator\">\n"
    "   <Interior ss:Color=\"#000000\" ss:Pattern=\"Solid\"/>\n"
    "  </Style>\n"
    "  <Style ss:ID=\"sessionRed\">\n"
    "   <Interior ss:Color=\"#FF0000\" ss:Pattern=\"Solid\"/>\n"
    "  </Style>\n"
    " </Styles>\n";

const char* XLS_FOOTER = "  </Table>\n </Worksheet>\n</Workbook>\n";

static const char* YELLOW_HEADERS[] = {
    "ADDRESS_UNCOMPRESSED", "ADDRESS_COMPRESSED", "PRIVATE_KEY_HEX",
    "PUBLIC_KEY_COMPRESSED", "PUBLIC_KEY_UNCOMPRESSED", "PRIVATE_KEY_WIF",
    "RIPEMD160", "SHA256"
};
static const char* GREEN_HEADERS[] = {
    "TOTAL_FUND", "TOTAL_SEND", "TOTAL_RECEIVE", "DATE_LAST_TRANSACTION", "DATE_FIRST_TRANSACTION"
};

static void write_xls_header_row(FILE* fp) {
    fprintf(fp, "   <Row>\n");
    for (int i = 0; i < 8; i++)
        fprintf(fp, "    <Cell ss:StyleID=\"hdrYellow\"><Data ss:Type=\"String\">%s</Data></Cell>\n", YELLOW_HEADERS[i]);
    for (int i = 0; i < 5; i++)
        fprintf(fp, "    <Cell ss:StyleID=\"hdrGreen\"><Data ss:Type=\"String\">%s</Data></Cell>\n", GREEN_HEADERS[i]);
    fprintf(fp, "   </Row>\n");
}

void write_session_separator_row(FILE* fp) {
    fprintf(fp, "   <Row>\n");
    for (int i = 0; i < 13; i++)
        fprintf(fp, "    <Cell ss:StyleID=\"sessionRed\"><Data ss:Type=\"String\"></Data></Cell>\n");
    fprintf(fp, "   </Row>\n");
}

void write_xls_data_row(FILE* fp, const AddressSet& addr) {
    fprintf(fp, "   <Row>\n");
    const char* cells[] = {
        addr.addr_uncompressed.c_str(),
        addr.addr_compressed.c_str(),
        addr.privkey_hex.c_str(),
        addr.pub_compressed.c_str(),
        addr.pub_uncompressed.c_str(),
        addr.wif.c_str(),
        addr.ripemd160_hex.c_str(),
        addr.sha256_hex.c_str(),
        addr.total_fund.c_str(),
        addr.total_send.c_str(),
        addr.total_receive.c_str(),
        addr.date_last_tx.c_str(),
        addr.date_first_tx.c_str()
    };
    for (int c = 0; c < 13; c++)
        fprintf(fp, "    <Cell><Data ss:Type=\"String\">%s</Data></Cell>\n", cells[c]);
    fprintf(fp, "   </Row>\n");
}


// =============================================================================
// File paths e data directory
// =============================================================================

static const char* DATA_DIR      = "RS1_FILE_ADDRESSES";
static const char* TRACE_FILE    = "RS1_FILE_ADDRESSES/global_traces.txt";

void ensure_data_dir() {
    mkdir(DATA_DIR, 0777);
    // Crea import.csv se non esiste
    std::string import_path = std::string(DATA_DIR) + "/import.csv";
    FILE* f = fopen(import_path.c_str(), "a");
    if (f) fclose(f);
}

// Data per nomi backup: DDMMYYYY
static std::string get_date_str() {
    time_t now = time(nullptr);
    struct tm ti;
    localtime_r(&now, &ti);
    char buf[32];
    sprintf(buf, "%02d%02d%04d", ti.tm_mday, ti.tm_mon + 1, ti.tm_year + 1900);
    return buf;
}

// Timestamp per log: DD_MM_YYYY__HH_MM_SSS
std::string get_log_timestamp() {
    auto now = std::chrono::system_clock::now();
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        now.time_since_epoch()) % 1000;
    time_t t = std::chrono::system_clock::to_time_t(now);
    struct tm ti;
    localtime_r(&t, &ti);
    char buf[64];
    sprintf(buf, "%02d_%02d_%04d__%02d_%02d_%03d",
            ti.tm_mday, ti.tm_mon + 1, ti.tm_year + 1900,
            ti.tm_hour, ti.tm_min, (int)ms.count());
    return buf;
}

// Scrivi una riga nel trace log
void write_trace(const std::string& msg) {
    FILE* f = fopen(TRACE_FILE, "a");
    if (f) {
        fprintf(f, "%s\n", msg.c_str());
        fclose(f);
    }
    // Solo su file, mai a schermo
}

// Crea backup di un file XLS
void create_backup(const std::string& filepath, const std::string& prefix) {
    std::ifstream src(filepath, std::ios::binary);
    if (!src.good()) return;
    std::string content((std::istreambuf_iterator<char>(src)),
                         std::istreambuf_iterator<char>());
    src.close();
    if (content.size() < 50) return; // file vuoto o troppo corto

    std::string date = get_date_str();
    std::string backup_path = std::string(DATA_DIR) + "/" + prefix + "_" + date + ".xls";
    std::ofstream dst(backup_path, std::ios::binary);
    if (dst.good()) {
        dst << content;
        dst.close();
        printf("  Backup creato: %s\n", backup_path.c_str());
    }
}

// Scrivi riga separatrice nera (13 celle)
static void write_separator_row(FILE* fp) {
    fprintf(fp, "   <Row>\n");
    for (int i = 0; i < 13; i++)
        fprintf(fp, "    <Cell ss:StyleID=\"separator\"><Data ss:Type=\"String\"></Data></Cell>\n");
    fprintf(fp, "   </Row>\n");
}

// Leggi contenuto XLS esistente fino a </Table> (escluso)
// Restituisce "" se file non esiste o non valido
static std::string read_xls_body(const std::string& filepath) {
    std::ifstream f(filepath);
    if (!f.good()) return "";
    std::string content((std::istreambuf_iterator<char>(f)),
                         std::istreambuf_iterator<char>());
    f.close();
    size_t pos = content.find("</Table>");
    if (pos == std::string::npos) return "";
    return content.substr(0, pos);
}

// =============================================================================
// XLS append: apri file esistente, aggiungi separator + nuove righe
// =============================================================================

// Apri un file XLS in modalita' append:
// - Se esiste: legge contenuto, rimuove footer, restituisce FILE* posizionato dopo ultimo dato
// - Se non esiste: crea nuovo con header
// In entrambi i casi, il chiamante scrive righe e poi chiude con XLS_FOOTER
// had_existing_data = true se il file aveva gia' righe dati
FILE* open_xls_append(const char* filepath, const char* worksheet_name, bool& had_existing_data) {
    had_existing_data = false;
    std::string existing_body = read_xls_body(filepath);

    FILE* fp = fopen(filepath, "w");
    if (!fp) return nullptr;

    if (!existing_body.empty()) {
        // File esistente: scrivi body esistente + riga separatrice nera
        fprintf(fp, "%s", existing_body.c_str());
        write_separator_row(fp);
        had_existing_data = true;
    } else {
        // File nuovo: scrivi header + intestazioni colonne
        fprintf(fp, "%s", XLS_HEADER);
        fprintf(fp, " <Worksheet ss:Name=\"%s\">\n  <Table>\n", worksheet_name);
        write_xls_header_row(fp);
    }

    return fp;
}

// =============================================================================
// Deduplicazione XLS
// =============================================================================

// Estrai valori celle da una riga XML <Row>...</Row>
static std::vector<std::string> extract_cell_values(const std::string& row_xml) {
    std::vector<std::string> cells;
    std::string tag_open = "<Data ss:Type=\"String\">";
    std::string tag_close = "</Data>";
    size_t pos = 0;
    while ((pos = row_xml.find(tag_open, pos)) != std::string::npos) {
        size_t val_start = pos + tag_open.size();
        size_t val_end = row_xml.find(tag_close, val_start);
        if (val_end == std::string::npos) break;
        cells.push_back(row_xml.substr(val_start, val_end - val_start));
        pos = val_end;
    }
    return cells;
}

// Conta celle non vuote
static int count_nonempty_cells(const std::vector<std::string>& cells) {
    int n = 0;
    for (const auto& c : cells)
        if (!c.empty()) n++;
    return n;
}

// Estrai righe <Row>...</Row> dal contenuto XLS (tra <Table> e </Table>)
static std::vector<std::string> extract_all_rows(const std::string& content) {
    std::vector<std::string> rows;
    size_t pos = 0;
    while (true) {
        size_t rs = content.find("   <Row>", pos);
        if (rs == std::string::npos) break;
        size_t re = content.find("   </Row>", rs);
        if (re == std::string::npos) break;
        re += 9; // "   </Row>"
        // Include trailing newline if present
        if (re < content.size() && content[re] == '\n') re++;
        rows.push_back(content.substr(rs, re - rs));
        pos = re;
    }
    return rows;
}

// Determina tipo riga
static bool is_header_row(const std::string& row_xml) {
    return row_xml.find("hdrYellow") != std::string::npos;
}

static bool is_separator_row(const std::string& row_xml) {
    return row_xml.find("separator") != std::string::npos;
}

// Restituisce chiave di identita' per dedup: indirizzo compressed (cell[1]) o uncompressed (cell[0])
static std::string get_row_identity(const std::vector<std::string>& cells) {
    if (cells.size() >= 2 && !cells[1].empty()) return cells[1]; // addr_compressed
    if (cells.size() >= 1 && !cells[0].empty()) return cells[0]; // addr_uncompressed
    return "";
}

// Deduplica un file XLS: tiene la riga con piu' informazioni
// Restituisce lista di (riga_numero, indirizzo) per le righe rimosse
std::vector<std::pair<int, std::string>> deduplicate_xls_file(const std::string& filepath) {
    std::vector<std::pair<int, std::string>> removed;

    std::ifstream fin(filepath);
    if (!fin.good()) return removed;
    std::string content((std::istreambuf_iterator<char>(fin)),
                         std::istreambuf_iterator<char>());
    fin.close();

    // Trova blocco <Table>...</Table>
    size_t table_start = content.find("<Table>");
    size_t table_end = content.find("</Table>");
    if (table_start == std::string::npos || table_end == std::string::npos) return removed;

    std::string pre_table = content.substr(0, table_start + 7); // include "<Table>\n"
    if (table_start + 7 < content.size() && content[table_start + 7] == '\n')
        pre_table = content.substr(0, table_start + 8);
    std::string post_table = content.substr(table_end); // "</Table>..."

    // Estrai tutte le righe
    std::vector<std::string> rows = extract_all_rows(content);
    if (rows.empty()) return removed;

    // Separa header, separatori e dati
    // Mappa: identity -> (indice_migliore, count_nonempty)
    std::map<std::string, std::pair<int, int>> best; // identity -> (row_index, info_count)
    std::vector<bool> keep(rows.size(), true);

    for (size_t i = 0; i < rows.size(); i++) {
        if (is_header_row(rows[i]) || is_separator_row(rows[i]))
            continue; // non toccare

        auto cells = extract_cell_values(rows[i]);
        std::string identity = get_row_identity(cells);
        if (identity.empty()) continue;

        int info_count = count_nonempty_cells(cells);

        auto it = best.find(identity);
        if (it == best.end()) {
            best[identity] = {(int)i, info_count};
        } else {
            // Doppione trovato
            int prev_idx = it->second.first;
            int prev_count = it->second.second;
            if (info_count > prev_count) {
                // Nuova riga ha piu' info: rimuovi la vecchia
                keep[prev_idx] = false;
                removed.push_back({prev_idx + 1, identity}); // 1-based
                it->second = {(int)i, info_count};
            } else {
                // Vecchia riga ha piu' (o uguale) info: rimuovi la nuova
                keep[i] = false;
                removed.push_back({(int)i + 1, identity}); // 1-based
            }
        }
    }

    if (removed.empty()) return removed;

    // Riscrivi il file senza le righe rimosse
    FILE* fp = fopen(filepath.c_str(), "w");
    if (!fp) return removed;

    fprintf(fp, "%s", pre_table.c_str());
    for (size_t i = 0; i < rows.size(); i++) {
        if (keep[i])
            fprintf(fp, "%s", rows[i].c_str());
    }
    fprintf(fp, "%s", post_table.c_str());
    fclose(fp);

    return removed;
}

// =============================================================================
// Host helpers
// =============================================================================

static void print_banner() {
    printf("\n");
    printf("  ╔══════════════════════════════════════════════════════════╗\n");
    printf("  ║              PRECISION v1.0 - Bitcoin Key Tool          ║\n");
    printf("  ║         GPU-Accelerated Key Derivation (CUDA)          ║\n");
    printf("  ╚══════════════════════════════════════════════════════════╝\n");
    printf("\n");
}

static void print_usage(const char* prog) {
    printf("  Usage:\n");
    printf("    %s                          Read data from RS1_FILE_ADDRESSES/import.csv (default)\n", prog);
    printf("    %s <input.csv>              Read data from custom CSV file\n", prog);
    printf("    %s --key <hex|wif|mnemonic>  Single key\n", prog);
    printf("\n");
    printf("  Input formats (auto-detected):\n");
    printf("    Hex privkey:  0x1 or 1 or 0123456789abcdef...\n");
    printf("    WIF:          5HueCGU8... or KwDiBf89...\n");
    printf("    Mnemonic:     abandon abandon abandon ... about\n");
    printf("    Compressed:   02/03 + 64 hex chars (66 total)\n");
    printf("    Uncompressed: 04 + 128 hex chars (130 total)\n");
    printf("    P2PKH addr:   1... (25-34 chars)\n");
    printf("    P2SH addr:    3... (25-34 chars)\n");
    printf("    Bech32 addr:  bc1...\n");
    printf("\n");
    printf("  Data directory: RS1_FILE_ADDRESSES/\n");
    printf("    import.csv                - Input file\n");
    printf("    complete_destination.xls  - Private keys -> full derivation (append)\n");
    printf("    only_addresses.xls        - Partial data: pubkeys/addresses (append)\n");
    printf("    global_traces.txt         - Operation log\n");
    printf("\n");
}

static const char* format_name(InputFormat fmt) {
    switch (fmt) {
        case FORMAT_HEX:                   return "Hex Private Key";
        case FORMAT_WIF:                   return "WIF";
        case FORMAT_MNEMONIC:              return "Mnemonic";
        case FORMAT_PUBKEY_COMPRESSED:     return "Compressed Public Key";
        case FORMAT_PUBKEY_UNCOMPRESSED:   return "Uncompressed Public Key";
        case FORMAT_ADDRESS_P2PKH:         return "P2PKH Address";
        case FORMAT_ADDRESS_P2SH:          return "P2SH Address";
        case FORMAT_ADDRESS_BECH32:        return "Bech32 Address";
        default:                           return "Unknown";
    }
}

static void print_partial_result(int idx, int total, const AddressSet& addr, const char* type_name) {
    printf("  ─────────────────────────────────────────────────────────\n");
    printf("  [%d/%d] (%s)\n", idx + 1, total, type_name);
    if (!addr.addr_compressed.empty())
        printf("  Addr Compr.    : %s\n", addr.addr_compressed.c_str());
    if (!addr.addr_uncompressed.empty())
        printf("  Addr Uncompr.  : %s\n", addr.addr_uncompressed.c_str());
    if (!addr.pub_compressed.empty())
        printf("  Pub Compr.     : %s\n", addr.pub_compressed.c_str());
    if (!addr.pub_uncompressed.empty())
        printf("  Pub Uncompr.   : %s\n", addr.pub_uncompressed.c_str());
    if (!addr.ripemd160_hex.empty())
        printf("  RIPEMD160      : %s\n", addr.ripemd160_hex.c_str());
    if (!addr.sha256_hex.empty())
        printf("  SHA256         : %s\n", addr.sha256_hex.c_str());
    printf("  Total Fund     : %s BTC\n", addr.total_fund.c_str());
    printf("  Total Send     : %s BTC\n", addr.total_send.c_str());
    printf("  Total Receive  : %s BTC\n", addr.total_receive.c_str());
    if (!addr.date_last_tx.empty())
        printf("  Last TX        : %s\n", addr.date_last_tx.c_str());
    if (!addr.date_first_tx.empty())
        printf("  First TX       : %s\n", addr.date_first_tx.c_str());
}

static void print_full_result(int idx, int total, const AddressSet& addr) {
    printf("  ─────────────────────────────────────────────────────────\n");
    printf("  [%d/%d]\n", idx + 1, total);
    printf("  Private Key    : %s\n", addr.privkey_hex.c_str());
    printf("  WIF            : %s\n", addr.wif.c_str());
    printf("  Pub Compr.     : %s\n", addr.pub_compressed.c_str());
    printf("  Pub Uncompr.   : %s\n", addr.pub_uncompressed.c_str());
    printf("  Addr Compr.    : %s\n", addr.addr_compressed.c_str());
    printf("  Addr Uncompr.  : %s\n", addr.addr_uncompressed.c_str());
    printf("  RIPEMD160      : %s\n", addr.ripemd160_hex.c_str());
    printf("  SHA256         : %s\n", addr.sha256_hex.c_str());
    printf("  Total Fund     : %s BTC\n", addr.total_fund.c_str());
    printf("  Total Send     : %s BTC\n", addr.total_send.c_str());
    printf("  Total Receive  : %s BTC\n", addr.total_receive.c_str());
    if (!addr.date_last_tx.empty())
        printf("  Last TX        : %s\n", addr.date_last_tx.c_str());
    if (!addr.date_first_tx.empty())
        printf("  First TX       : %s\n", addr.date_first_tx.c_str());
}

// =============================================================================
// Batch CLI mode (modalita' diretta senza TUI)
// =============================================================================

static int run_batch_cli(int argc, char* argv[]) {
    print_banner();
    ensure_data_dir();

    std::vector<std::string> raw_inputs;
    std::string file_import    = std::string(DATA_DIR) + "/import.csv";
    std::string file_addresses = std::string(DATA_DIR) + "/only_addresses.xls";
    std::string file_complete  = std::string(DATA_DIR) + "/complete_destination.xls";

    if (argc >= 3 && std::string(argv[1]) == "--key") {
        std::string key_str;
        for (int i = 2; i < argc; i++) {
            if (i > 2) key_str += " ";
            key_str += argv[i];
        }
        raw_inputs.push_back(key_str);
    } else if (argc >= 3 && std::string(argv[1]) == "--batch") {
        const char* input_file = argv[2];
        raw_inputs = read_keys_from_file(input_file);
        if (raw_inputs.empty()) {
            fprintf(stderr, "  Error: no valid data found in '%s'\n\n", input_file);
            return 1;
        }
    } else {
        std::string input_file = (argc >= 2) ? argv[1] : file_import;
        raw_inputs = read_keys_from_file(input_file);
        if (raw_inputs.empty()) {
            fprintf(stderr, "  Error: no valid data found in '%s'\n\n", input_file.c_str());
            return 1;
        }
    }

    // Parse all inputs and separate by type
    std::vector<ParsedInput> private_keys;
    std::vector<ParsedInput> other_data;

    for (const auto& raw : raw_inputs) {
        ParsedInput pi;
        if (parse_input(raw, pi)) {
            if (is_private_key_format(pi.format)) {
                private_keys.push_back(pi);
            } else {
                other_data.push_back(pi);
            }
        } else {
            fprintf(stderr, "  Warning: skipping unrecognized input: %s\n", raw.c_str());
        }
    }

    printf("  Detected: %zu private key(s), %zu other data (pubkey/address)\n",
           private_keys.size(), other_data.size());
    printf("  Output:   %s (private keys)\n", file_complete.c_str());
    printf("            %s (partial data)\n\n", file_addresses.c_str());

    // =========================================================================
    // Crea backup dei file XLS esistenti prima di modificarli
    // =========================================================================
    printf("  Creazione backup...\n");
    create_backup(file_addresses, "only");
    create_backup(file_complete, "complete");

    // Init blockchain queries
    blockchain_init();

    // =========================================================================
    // Processa other_data -> only_addresses.xls (append)
    // =========================================================================
    if (!other_data.empty()) {
        bool had_existing = false;
        FILE* fp_other = open_xls_append(file_addresses.c_str(), "Only Addresses", had_existing);
        if (fp_other) {
            size_t other_total = other_data.size();

            // Fase 1: genera tutti gli AddressSet e raccogli indirizzi da queryare
            std::vector<AddressSet> other_addrs(other_total);
            std::vector<std::string> other_query_addrs(other_total);
            for (size_t i = 0; i < other_total; i++) {
                other_addrs[i] = generate_partial_addresses(other_data[i]);
                other_query_addrs[i] = get_queryable_address(other_addrs[i], other_data[i]);
            }

            // Fase 2: query blockchain parallele
            printf("  Blockchain query (other): 0/%zu ...\r", other_total);
            fflush(stdout);
            std::vector<BlockchainInfo> other_bci;
            query_address_info_batch(other_query_addrs, other_bci, 8,
                [other_total](int done, int total) {
                    printf("  Blockchain query (other): %d/%d ...\r", done, (int)other_total);
                    fflush(stdout);
                });
            printf("\n");

            // Fase 3: riempi risultati e scrivi righe XLS
            for (size_t i = 0; i < other_total; i++) {
                if (other_bci[i].success) {
                    other_addrs[i].total_fund    = satoshi_to_btc(other_bci[i].total_fund);
                    other_addrs[i].total_send    = satoshi_to_btc(other_bci[i].total_send);
                    other_addrs[i].total_receive = satoshi_to_btc(other_bci[i].total_receive);
                    other_addrs[i].date_last_tx  = other_bci[i].date_last_tx;
                    other_addrs[i].date_first_tx = other_bci[i].date_first_tx;
                }
                print_partial_result((int)i, (int)other_total, other_addrs[i], format_name(other_data[i].format));
                write_xls_data_row(fp_other, other_addrs[i]);
            }

            fprintf(fp_other, "%s", XLS_FOOTER);
            fclose(fp_other);

            // Trace log
            std::string ts = get_log_timestamp();
            write_trace(ts + " >>> aggiunti n." + std::to_string(other_total)
                        + " indirizzi nel file only_addresses.xls");

            printf("\n  Appended %zu item(s) to %s\n\n", other_total, file_addresses.c_str());

            // Deduplicazione
            auto removed = deduplicate_xls_file(file_addresses);
            if (!removed.empty()) {
                for (const auto& r : removed) {
                    std::string ts2 = get_log_timestamp();
                    write_trace(ts2 + " >>> eliminato indirizzo doppio riga "
                                + std::to_string(r.first) + " address " + r.second
                                + " in only_addresses.xls");
                }
                printf("  Dedup: rimossi %zu doppioni da %s\n\n", removed.size(), file_addresses.c_str());
            }
        } else {
            fprintf(stderr, "  Error: cannot open %s for writing\n", file_addresses.c_str());
        }
    }

    // =========================================================================
    // Process private keys on GPU -> complete_destination.xls (append)
    // =========================================================================
    if (private_keys.empty()) {
        if (other_data.empty()) {
            fprintf(stderr, "  Error: no valid data to process\n\n");
            blockchain_cleanup();
            return 1;
        }
        printf("  No private keys to process on GPU. Done.\n\n");
        blockchain_cleanup();
        return 0;
    }

    size_t total = private_keys.size();

    // GPU init
    int device_count = 0;
    cudaGetDeviceCount(&device_count);
    if (device_count == 0) {
        fprintf(stderr, "  Error: no CUDA-capable GPU found\n\n");
        blockchain_cleanup();
        return 1;
    }

    cudaSetDevice(0);
    cudaDeviceProp prop;
    cudaGetDeviceProperties(&prop, 0);
    printf("  GPU: %s (%d SMs)\n\n", prop.name, prop.multiProcessorCount);

    auto t_start = std::chrono::high_resolution_clock::now();

    // =====================================================================
    // Fase 1: GPU batch — genera tutti gli AddressSet
    // =====================================================================
    printf("  [Fase 1/3] GPU derivation di %zu chiavi...\n", total);

    const int BATCH_SIZE = 1024;
    size_t num_batches = (total + BATCH_SIZE - 1) / BATCH_SIZE;

    uint256_t* d_privkeys;
    KeyDerivationResult* d_results;
    cudaMalloc(&d_privkeys, BATCH_SIZE * sizeof(uint256_t));
    cudaMalloc(&d_results, BATCH_SIZE * sizeof(KeyDerivationResult));

    std::vector<KeyDerivationResult> h_results(BATCH_SIZE);
    std::vector<AddressSet> all_addrs(total);

    size_t processed = 0;
    for (size_t batch = 0; batch < num_batches; batch++) {
        size_t batch_start = batch * BATCH_SIZE;
        size_t batch_count = std::min((size_t)BATCH_SIZE, total - batch_start);

        std::vector<uint256_t> h_privkeys(batch_count);
        for (size_t i = 0; i < batch_count; i++)
            h_privkeys[i] = private_keys[batch_start + i].privkey;

        cudaMemcpy(d_privkeys, h_privkeys.data(), batch_count * sizeof(uint256_t), cudaMemcpyHostToDevice);

        int threads = 256;
        int blocks = ((int)batch_count + threads - 1) / threads;
        batch_derive_kernel<<<blocks, threads>>>(d_privkeys, d_results, (int)batch_count);
        cudaDeviceSynchronize();

        cudaError_t err = cudaGetLastError();
        if (err != cudaSuccess) {
            fprintf(stderr, "  CUDA error: %s\n", cudaGetErrorString(err));
            break;
        }

        cudaMemcpy(h_results.data(), d_results, batch_count * sizeof(KeyDerivationResult), cudaMemcpyDeviceToHost);

        for (size_t i = 0; i < batch_count; i++)
            all_addrs[processed + i] = generate_addresses(h_results[i], private_keys[batch_start + i].privkey);

        processed += batch_count;
    }

    cudaFree(d_privkeys);
    cudaFree(d_results);

    printf("  GPU derivation completata: %zu chiavi\n\n", processed);

    // =====================================================================
    // Fase 2: Raccogli indirizzi e query blockchain parallele
    // =====================================================================
    printf("  [Fase 2/3] Blockchain query di %zu indirizzi (8 thread)...\n", processed);

    std::vector<std::string> query_addrs(processed);
    for (size_t i = 0; i < processed; i++)
        query_addrs[i] = all_addrs[i].addr_compressed;

    std::vector<BlockchainInfo> bci_results;
    query_address_info_batch(query_addrs, bci_results, 8,
        [processed](int done, int total_q) {
            printf("  Blockchain query: %d/%zu ...\r", done, processed);
            fflush(stdout);
        });
    printf("  Blockchain query: %zu/%zu completata.    \n\n", processed, processed);

    // =====================================================================
    // Fase 3: Scrivi XLS con risultati completi (append)
    // =====================================================================
    printf("  [Fase 3/3] Scrittura %s ...\n", file_complete.c_str());

    bool had_existing = false;
    FILE* fp_full = open_xls_append(file_complete.c_str(), "Complete Destination", had_existing);
    if (!fp_full) {
        fprintf(stderr, "  Error: cannot open %s for writing\n\n", file_complete.c_str());
        blockchain_cleanup();
        return 1;
    }

    for (size_t i = 0; i < processed; i++) {
        if (bci_results[i].success) {
            all_addrs[i].total_fund    = satoshi_to_btc(bci_results[i].total_fund);
            all_addrs[i].total_send    = satoshi_to_btc(bci_results[i].total_send);
            all_addrs[i].total_receive = satoshi_to_btc(bci_results[i].total_receive);
            all_addrs[i].date_last_tx  = bci_results[i].date_last_tx;
            all_addrs[i].date_first_tx = bci_results[i].date_first_tx;
        }
        print_full_result((int)i, (int)processed, all_addrs[i]);
        write_xls_data_row(fp_full, all_addrs[i]);
    }

    fprintf(fp_full, "%s", XLS_FOOTER);
    fclose(fp_full);

    // Trace log
    {
        std::string ts = get_log_timestamp();
        write_trace(ts + " >>> aggiunti n." + std::to_string(processed)
                    + " indirizzi nel file complete_destination.xls");
    }

    // Deduplicazione
    auto removed = deduplicate_xls_file(file_complete);
    if (!removed.empty()) {
        for (const auto& r : removed) {
            std::string ts = get_log_timestamp();
            write_trace(ts + " >>> eliminato indirizzo doppio riga "
                        + std::to_string(r.first) + " address " + r.second
                        + " in complete_destination.xls");
        }
        printf("  Dedup: rimossi %zu doppioni da %s\n\n", removed.size(), file_complete.c_str());
    }

    auto t_end = std::chrono::high_resolution_clock::now();
    double elapsed = std::chrono::duration<double>(t_end - t_start).count();

    printf("\n  ═══════════════════════════════════════════════════════════\n");
    printf("  Done! %zu key(s) processed in %.3f seconds\n", processed, elapsed);
    if (elapsed > 0)
        printf("  Speed: %.1f keys/second\n", processed / elapsed);
    printf("  Saved: %s (%zu private keys)\n", file_complete.c_str(), processed);
    if (!other_data.empty())
        printf("         %s (%zu partial entries)\n", file_addresses.c_str(), other_data.size());
    printf("  ═══════════════════════════════════════════════════════════\n\n");

    blockchain_cleanup();
    return 0;
}

// =============================================================================
// Main - TUI o batch CLI
// =============================================================================

#include "include/tui.h"

int main(int argc, char* argv[]) {
    umask(0);  // Mai bloccare permessi file

    // --help / -h: mostra usage
    if (argc >= 2 && (std::string(argv[1]) == "--help" || std::string(argv[1]) == "-h")) {
        print_banner();
        print_usage(argv[0]);
        return 0;
    }

    // --key: modalita' batch diretta (singola chiave)
    if (argc >= 3 && std::string(argv[1]) == "--key") {
        return run_batch_cli(argc, argv);
    }

    // --batch <file>: modalita' batch diretta (file CSV)
    if (argc >= 3 && std::string(argv[1]) == "--batch") {
        return run_batch_cli(argc, argv);
    }

    // Nessun argomento: TUI interattiva
    tui_run(argc, argv);
    return 0;
}
