#include "config_parser.h"
#include "hex_utils.h"
#include <stdexcept>
#include <unordered_map>
#include <fstream>
#include <sstream>
#include <algorithm>

// ============================================================================
// Funzione helper: interpreta numeri normali o espressioni tipo "1<<28"
// ============================================================================
static long long parse_shift_or_number(const std::string& value) {
    if (value.find("<<") != std::string::npos) {
        size_t pos = value.find("<<");
        long long base  = std::stoll(value.substr(0, pos));
        int       shift = std::stoi(value.substr(pos + 2));
        return base << shift;
    }
    return std::stoll(value);
}

// ============================================================================
// PARSE CONFIG DA MAPPA
// ============================================================================
Config parse_config(const std::unordered_map<std::string, std::string>& config_map_in) {
    Config config;
    std::unordered_map<std::string, std::string> config_map = config_map_in;   // local copy: client mode fills defaults

    // ---------------- RANGE ----------------
    // Client mode (SERVER_ADDRESS set): range, key and MAX_HOPS come from the
    // server, so they are optional here. Standalone still requires them.
    const bool net_client_cfg = config_map.count("SERVER_ADDRESS") && !config_map.at("SERVER_ADDRESS").empty();
    if (net_client_cfg && !config_map.count("START_RANGE")) config_map["START_RANGE"] = "0";
    if (net_client_cfg && !config_map.count("END_RANGE"))   config_map["END_RANGE"]   = "0";
    if (net_client_cfg && !config_map.count("PUBLIC_KEY"))  config_map["PUBLIC_KEY"]  = "";
    if (net_client_cfg && !config_map.count("MAX_HOPS"))    config_map["MAX_HOPS"]    = "8192";
    config.range_start    = hex_to_uint256(config_map.at("START_RANGE"));
    config.range_end      = hex_to_uint256(config_map.at("END_RANGE"));
    config.public_key_hex = config_map.at("PUBLIC_KEY");

    // ---------------- MAX_HOPS ----------------
    config.max_hops = std::stoi(config_map.at("MAX_HOPS"));

    // ---------------- DP_MODULUS ----------------
    if (config_map.count("DP_MODULUS"))
        config.dp_modulus = std::stoull(config_map.at("DP_MODULUS"));
    else
        config.dp_modulus = 512;

    // ---------------- DP_AUTO ----------------
    if (config_map.count("DP_AUTO"))
        config.dp_auto = (std::stoi(config_map.at("DP_AUTO")) != 0);
    else
        config.dp_auto = false;

    // ---------------- DP_OVERHEAD_TARGET ----------------
    if (config_map.count("DP_OVERHEAD_TARGET"))
        config.dp_overhead_target = std::stod(config_map.at("DP_OVERHEAD_TARGET"));
    else
        config.dp_overhead_target = 0.25;

    // ---------------- USE_CPU_HASH_ONLY ----------------
    if (config_map.count("USE_CPU_HASH_ONLY"))
        config.use_cpu_hash_only = (std::stoi(config_map.at("USE_CPU_HASH_ONLY")) != 0);
    else
        config.use_cpu_hash_only = false;

    // ---------------- SERVER_ADDRESS / NET_BATCH_SIZE (client/server mode) ----------------
    if (config_map.count("SERVER_ADDRESS"))
        config.server_address = config_map.at("SERVER_ADDRESS");
    if (config_map.count("NET_BATCH_SIZE"))
        config.net_batch_size = std::stoi(config_map.at("NET_BATCH_SIZE"));
    if (config.net_batch_size < 64 || config.net_batch_size > 65536)
        throw std::runtime_error("NET_BATCH_SIZE must be in [64, 65536]");

    // ---------------- DP_STREAM_INTERVAL ----------------
    if (config_map.count("DP_STREAM_INTERVAL"))
        config.dp_stream_interval = std::stoi(config_map.at("DP_STREAM_INTERVAL"));
    else
        config.dp_stream_interval = 4;

    // ---------------- BLOCK_SIZE ----------------
    if (config_map.count("BLOCK_SIZE"))
        config.block_size = std::stoi(config_map.at("BLOCK_SIZE"));
    else
        config.block_size = 256;

    if (config.block_size < 1 || config.block_size > 1024)
        throw std::runtime_error("BLOCK_SIZE must be between 1 and 1024");

    // ---------------- NUM_BLOCKS ----------------
    // 0 = auto-detect from GPU occupancy (recommended)
    if (config_map.count("NUM_BLOCKS"))
        config.num_blocks = std::stoi(config_map.at("NUM_BLOCKS"));
    else
        config.num_blocks = 0;

    if (config.num_blocks < 0 || config.num_blocks > 65536)
        throw std::runtime_error("NUM_BLOCKS must be between 0 and 65536");

    // ---------------- SM_COUNT ----------------
    // 0 = auto-detect from GPU hardware (recommended)
    if (config_map.count("SM_COUNT"))
        config.sm_count = std::stoi(config_map.at("SM_COUNT"));
    else
        config.sm_count = 0;

    // ---------------- KNOWN_PRIVATE_KEY ----------------
    if (config_map.count("KNOWN_PRIVATE_KEY"))
        config.known_private_key = hex_to_uint256(config_map.at("KNOWN_PRIVATE_KEY"));
    else
        config.known_private_key = {{0,0,0,0}};

    // ---------------- TAME_SEEDS ----------------
    // 0 = auto-calculate from VRAM (recommended)
    if (config_map.count("TAME_SEEDS"))
        config.num_tame = std::stoi(config_map.at("TAME_SEEDS"));
    else
        config.num_tame = 0;

    // ---------------- WILD_KANGAROOS ----------------
    // 0 = auto-calculate from VRAM (recommended)
    if (config_map.count("WILD_KANGAROOS"))
        config.num_wild = std::stoi(config_map.at("WILD_KANGAROOS"));
    else
        config.num_wild = 0;
   
    // ---------------- LOG_N_ROUND ----------------
    if (config_map.count("LOG_N_ROUND"))
        config.log_n_round = std::stoi(config_map.at("LOG_N_ROUND"));
    else
        config.log_n_round = 0;

    // ---------------- HASH_CAPACITY ----------------
    // 0 = auto-calculate from VRAM (recommended)
    if (config_map.count("HASH_CAPACITY"))
        config.hash_capacity = parse_shift_or_number(config_map.at("HASH_CAPACITY"));
    else
        config.hash_capacity = 0;

    if (config.hash_capacity != 0 && (config.hash_capacity < (1LL << 10) || config.hash_capacity > (1LL << 31)))
        throw std::runtime_error("HASH_CAPACITY must be 0 (auto) or between 1K and 2B entries");

    // ---------------- STRIDE ----------------
    if (config_map.count("STRIDE"))
        config.stride_raw = config_map.at("STRIDE");
    else
        config.stride_raw = "AUTO";

    // ========================================================================
    // NUOVI PARAMETRI
    // ========================================================================

    // ---------------- DP_CHECK_INTERVAL ----------------
    if (config_map.count("DP_CHECK_INTERVAL"))
        config.dp_check_interval = std::stoi(config_map.at("DP_CHECK_INTERVAL"));
    else
        config.dp_check_interval = 32;   // default

    // ---------------- JUMP_TABLE_SIZE ----------------
    if (config_map.count("JUMP_TABLE_SIZE"))
        config.jump_table_size = std::stoi(config_map.at("JUMP_TABLE_SIZE"));
    else
        config.jump_table_size = 512;   // SOTA default (RCKangaroo JMP_CNT=512)

    // Validate power of 2 and range [32, 512]
    {
        int jts = config.jump_table_size;
        if (jts < 32 || jts > 512 || (jts & (jts - 1)) != 0)
            throw std::runtime_error("JUMP_TABLE_SIZE must be a power of 2 between 32 and 512");
    }

    // ---------------- JUMP_TABLE_SEED ----------------
    if (config_map.count("JUMP_TABLE_SEED"))
        config.jump_table_seed = std::stoull(config_map.at("JUMP_TABLE_SEED"));
    else
        config.jump_table_seed = 0;  // 0 = time-based

    // ---------------- NUM_GPUS ----------------
    if (config_map.count("NUM_GPUS"))
        config.num_gpus = std::stoi(config_map.at("NUM_GPUS"));
    else
        config.num_gpus = 0;   // 0 = auto-detect

    // ---------------- CHECKPOINT_INTERVAL ----------------
    if (config_map.count("CHECKPOINT_INTERVAL"))
        config.checkpoint_interval = std::stoi(config_map.at("CHECKPOINT_INTERVAL"));
    else
        config.checkpoint_interval = 900;   // default 15 minutes

    // ---------------- KANGAROOS_PER_THREAD ----------------
    if (config_map.count("KANGAROOS_PER_THREAD"))
        config.kangaroos_per_thread = std::stoi(config_map.at("KANGAROOS_PER_THREAD"));
    else
        config.kangaroos_per_thread = 16;

    {
        int kpt = config.kangaroos_per_thread;
        if (kpt < 1 || kpt > 64 || (kpt != 1 && kpt != 2 && kpt != 4 && kpt != 8 && kpt != 16 && kpt != 24 && kpt != 32 && kpt != 64))
            throw std::runtime_error("KANGAROOS_PER_THREAD must be 1,2,4,8,16,24,32, or 64");
        if (kpt > 1) {
            if (config.num_tame % kpt != 0)
                throw std::runtime_error("TAME_SEEDS must be divisible by KANGAROOS_PER_THREAD");
            if (config.num_wild % kpt != 0)
                throw std::runtime_error("WILD_KANGAROOS must be divisible by KANGAROOS_PER_THREAD");
        }
    }

    // ---------------- STEPS_PER_CYCLE ----------------
    if (config_map.count("STEPS_PER_CYCLE"))
        config.steps_per_cycle = std::stoi(config_map.at("STEPS_PER_CYCLE"));
    else
        config.steps_per_cycle = 1024;

    if (config.steps_per_cycle < 32 || config.steps_per_cycle > 8192)
        throw std::runtime_error("STEPS_PER_CYCLE must be between 32 and 8192");

    // ---------------- CONVERSION_AFFINE ----------------
    if (config_map.count("CONVERSION_AFFINE")) {
        std::string v = config_map.at("CONVERSION_AFFINE");

        if (v == "AUTO" || v == "auto") {
            config.affine_auto = true;
            config.affine_interval = 0;
        } else {
            config.affine_auto = false;
            config.affine_interval = std::stoi(v);
        }
    } else {
        config.affine_auto = true;   // default
        config.affine_interval = 0;
    }

    return config;
}

// ============================================================================
// PARSE CONFIG DA FILE
// ============================================================================
Config parse_config(const std::string& path) {
    std::ifstream in(path);
    if (!in.is_open())
        throw std::runtime_error("Could not open config file: " + path);

    std::unordered_map<std::string, std::string> map;
    std::string line;

    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#')
            continue;

        std::string key, value;
        std::istringstream iss(line);

        if (std::getline(iss, key, '=') && std::getline(iss, value)) {
            key.erase(std::remove_if(key.begin(), key.end(), ::isspace), key.end());
            value.erase(0, value.find_first_not_of(" \t"));
            value.erase(value.find_last_not_of(" \t") + 1);
            map[key] = value;
        }
    }

    return parse_config(map);
}

