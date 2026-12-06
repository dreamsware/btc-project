#include "net_server.h"
#include "net_common.h"
#include "cpu_uint256_math.h"
#include "hex_utils.h"
#include "uint256_utils.h"
#include "server_util.h"
#include "dp_auto.h"
#include "version.h"

#include <cstdio>
#include <cstring>
#include <cmath>
#include <algorithm>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <csignal>
#include <unistd.h>
#include <sys/socket.h>
#include <netinet/in.h>

// ============================================================================
// Parse server config from file
// ============================================================================
ServerConfig parse_server_config(const std::string& path) {
    std::ifstream in(path);
    if (!in.is_open())
        throw std::runtime_error("Cannot open server config: " + path);

    std::unordered_map<std::string, std::string> map;
    std::string line;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::string key, value;
        std::istringstream iss(line);
        if (std::getline(iss, key, '=') && std::getline(iss, value)) {
            key.erase(std::remove_if(key.begin(), key.end(), ::isspace), key.end());
            value.erase(0, value.find_first_not_of(" \t"));
            value.erase(value.find_last_not_of(" \t") + 1);
            map[key] = value;
        }
    }

    ServerConfig cfg;
    cfg.range_start    = hex_to_uint256(map.at("START_RANGE"));
    cfg.range_end      = hex_to_uint256(map.at("END_RANGE"));
    cfg.public_key_hex = map.at("PUBLIC_KEY");

    if (map.count("SERVER_PORT"))          cfg.port = (uint16_t)std::stoi(map["SERVER_PORT"]);
    if (map.count("SERVER_HASH_CAPACITY")) cfg.hash_capacity = (size_t)std::stoull(map["SERVER_HASH_CAPACITY"]);
    if (map.count("CHECKPOINT_INTERVAL"))  cfg.checkpoint_interval = std::stoi(map["CHECKPOINT_INTERVAL"]);
    if (map.count("JUMP_TABLE_SIZE"))      cfg.jump_table_size = std::stoi(map["JUMP_TABLE_SIZE"]);
    if (map.count("JUMP_TABLE_SEED"))      cfg.jump_table_seed = std::stoull(map["JUMP_TABLE_SEED"]);
    if (map.count("DP_MODULUS"))           cfg.dp_modulus = std::stoull(map["DP_MODULUS"]);
    if (map.count("MAX_HOPS"))             cfg.max_hops = std::stoi(map["MAX_HOPS"]);
    if (map.count("KANGAROOS_PER_THREAD")) cfg.kangaroos_per_thread = std::stoi(map["KANGAROOS_PER_THREAD"]);
    if (map.count("STEPS_PER_CYCLE"))      cfg.steps_per_cycle = std::stoi(map["STEPS_PER_CYCLE"]);
    if (map.count("DP_CHECK_INTERVAL"))    cfg.dp_check_interval = std::stoi(map["DP_CHECK_INTERVAL"]);
    if (map.count("DP_OVERHEAD_TARGET"))   cfg.dp_overhead_target = std::stod(map["DP_OVERHEAD_TARGET"]);
    if (map.count("MAX_CLIENTS"))          cfg.max_clients = std::stoi(map["MAX_CLIENTS"]);

    return cfg;
}

// ============================================================================
// Constructor
// ============================================================================
LightspeedServer::LightspeedServer(const ServerConfig& config)
    : config_(config)
{
    // Compute range geometry
    uint256_t range_size = cpu_uint256_sub(config_.range_end, config_.range_start);
    uint256_t half_range;
    half_range.limbs[3] = range_size.limbs[3] >> 1;
    half_range.limbs[2] = (range_size.limbs[2] >> 1) | (range_size.limbs[3] << 63);
    half_range.limbs[1] = (range_size.limbs[1] >> 1) | (range_size.limbs[2] << 63);
    half_range.limbs[0] = (range_size.limbs[0] >> 1) | (range_size.limbs[1] << 63);

    uint256_t h_n = glv::SECP256K1_N;
    mid_key_ = cpu_mod_add(config_.range_start, half_range, h_n);

    for (int i = 3; i >= 0; i--) {
        if (half_range.limbs[i] != 0) {
            half_range_bits_ = i * 64 + (64 - __builtin_clzll(half_range.limbs[i]));
            break;
        }
    }

    // Auto hash capacity: based on range bits
    if (config_.hash_capacity == 0) {
        // ~4 * sqrt(range) entries, but never more than 60% of physical RAM
        int target_bits = half_range_bits_ / 2 + 2;
        if (target_bits < 20) target_bits = 20;
        size_t want = 1ULL << std::min(target_bits, 40);
        double ram = (double)sysconf(_SC_PHYS_PAGES) * (double)sysconf(_SC_PAGE_SIZE);
        size_t cap_ram = (size_t)(ram * 0.60 / sizeof(ServerDPEntry));
        if (want > cap_ram) {
            fprintf(stderr, "[SERVER] Hash capacity limited by RAM: wanted %zu, RAM allows %zu\n", want, cap_ram);
            want = cap_ram;
        }
        config_.hash_capacity = want;
    }

    // Auto DP modulus
    if (config_.dp_modulus == 0) {
        // Will be set properly once first client connects and reports kangaroo count
        // Default to a reasonable value based on range
        int dp_bits = (half_range_bits_ + 1) / 4;
        if (dp_bits < 8) dp_bits = 8;
        if (dp_bits > 20) dp_bits = 20;
        config_.dp_modulus = 1ULL << dp_bits;
    }

    fprintf(stderr, "[SERVER] Range: %d bits (half: %d bits)\n",
            half_range_bits_ + 1, half_range_bits_);
    fprintf(stderr, "[SERVER] Mid key: 0x%s\n", uint256_to_hex(mid_key_).c_str());
    fprintf(stderr, "[SERVER] Hash capacity: %zu (%.1f GB)\n",
            config_.hash_capacity,
            config_.hash_capacity * sizeof(ServerDPEntry) / (1024.0 * 1024.0 * 1024.0));
    fprintf(stderr, "[SERVER] DP modulus: %lu (2^%.1f)\n",
            (unsigned long)config_.dp_modulus, log2((double)config_.dp_modulus));

    // Every client must walk the SAME jump table, so the server fixes the seed.
    if (config_.jump_table_seed == 0) {
        config_.jump_table_seed = (uint64_t)std::chrono::steady_clock::now().time_since_epoch().count() | 1ULL;
        fprintf(stderr, "[SERVER] JUMP_TABLE_SEED=0 -> generated %lu (sent to all clients)\n",
                (unsigned long)config_.jump_table_seed);
    }

    // Allocate hash table
    hash_table_ = new ServerHashTable(config_.hash_capacity);

    // Initialize resolver
    resolver_init(mid_key_, config_.public_key_hex, config_.range_start, config_.range_end);
}

LightspeedServer::~LightspeedServer() {
    shutdown();
    delete hash_table_;
}

// ============================================================================
// run — main server loop
// ============================================================================
void LightspeedServer::run() {
    running_.store(true);
    start_time_ = std::chrono::steady_clock::now();

    // Try loading checkpoint
    std::string ckpt_path = "lightspeed_server.ckpt";
    if (hash_table_->load_checkpoint(ckpt_path)) {
        fprintf(stderr, "[SERVER] Checkpoint loaded: %zu DPs\n", hash_table_->size());
    }

    // Start threads
    std::thread listener(&LightspeedServer::listener_thread, this);
    std::thread inserter(&LightspeedServer::inserter_thread, this);
    std::thread stats(&LightspeedServer::stats_thread, this);
    std::thread ckpt(&LightspeedServer::checkpoint_thread, this);


    // Wait for solution or shutdown. The listener sits in accept(), so the
    // inserter is joined first and shutdown() is what unblocks the listener.
    inserter.join();
    if (solution_found_.load()) {
        // Give clients up to 10 s to pick up the key and disconnect on their own.
        for (int i = 0; i < 100; i++) {
            { std::lock_guard<std::mutex> g(clients_mutex_); if (clients_.empty()) break; }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    }
    shutdown();
    listener.join();
    stats.join();
    ckpt.join();
}

// ============================================================================
// shutdown
// ============================================================================
void LightspeedServer::shutdown() {
    if (!running_.load()) return;
    running_.store(false);

    // Wake up inserter thread
    queue_cv_.notify_all();

    // Close listen socket to unblock accept()
    if (listen_fd_ >= 0) {
        close_socket(listen_fd_);
        listen_fd_ = -1;
    }

    // Close all client connections
    std::lock_guard<std::mutex> guard(clients_mutex_);
    for (auto* conn : clients_) {
        if (conn->fd >= 0) close_socket(conn->fd);
    }
}

// ============================================================================
// Listener thread: accept new connections
// ============================================================================
void LightspeedServer::listener_thread() {
    listen_fd_ = tcp_listen(config_.port);
    if (listen_fd_ < 0) {
        fprintf(stderr, "[SERVER] Failed to listen on port %u\n", config_.port);
        running_.store(false);
        return;
    }

    fprintf(stderr, "[SERVER] READY: listening on port %u, waiting for clients...\n", config_.port);

    while (running_.load()) {
        struct sockaddr_storage addr;
        socklen_t addrlen = sizeof(addr);
        int client_fd = accept(listen_fd_, (struct sockaddr*)&addr, &addrlen);
        if (client_fd < 0) {
            if (!running_.load()) break;
            perror("[SERVER] accept");
            continue;
        }

        configure_socket(client_fd);

        // Check max clients
        {
            std::lock_guard<std::mutex> guard(clients_mutex_);
            if ((int)clients_.size() >= config_.max_clients) {
                fprintf(stderr, "[SERVER] Max clients reached, rejecting connection\n");
                close_socket(client_fd);
                continue;
            }
        }

        // Spawn client handler thread
        auto* conn = new ClientConnection();
        conn->fd = client_fd;
        conn->last_activity = std::chrono::steady_clock::now();

        {
            std::lock_guard<std::mutex> guard(clients_mutex_);
            clients_.push_back(conn);
        }

        conn->handler_thread = std::thread(&LightspeedServer::client_handler, this, client_fd);
        conn->handler_thread.detach();

        fprintf(stderr, "[SERVER] New connection (fd=%d)\n", client_fd);
    }
}

// ============================================================================
// Client handler thread (one per client)
// ============================================================================
void LightspeedServer::client_handler(int client_fd) {
    // Find our connection object
    ClientConnection* conn = nullptr;
    {
        std::lock_guard<std::mutex> guard(clients_mutex_);
        for (auto* c : clients_) {
            if (c->fd == client_fd) { conn = c; break; }
        }
    }
    if (!conn) return;

    MsgHeader header;
    std::vector<uint8_t> payload;

    while (running_.load()) {
        if (!recv_message(client_fd, header, payload)) {
            fprintf(stderr, "[SERVER] Client %u disconnected\n", conn->client_id);
            break;
        }

        conn->last_activity = std::chrono::steady_clock::now();
        MsgType type = (MsgType)header.type;

        // Solved: keep the socket open and answer whatever the client sends with
        // the key. Closing now would RST the client and destroy the unread
        // SOLUTION_FOUND it has not yet picked up.
        if (solution_found_.load()) {
            PayloadSolution sol = {};
            sol.private_key = solution_key_;
            sol.solving_client_id = solving_client_id_;
            if (!send_message(client_fd, MsgType::SOLUTION_FOUND, &sol, sizeof(sol))) break;
            continue;
        }

        switch (type) {
            case MsgType::CLIENT_HELLO:
                if (!handle_client_hello(client_fd, payload, *conn)) goto cleanup;
                break;

            case MsgType::CLIENT_READY:
                if (!handle_client_ready(client_fd, payload, *conn)) goto cleanup;
                break;

            case MsgType::DP_BATCH:
                if (!handle_dp_batch(client_fd, payload, *conn)) goto cleanup;
                break;

            case MsgType::CLIENT_STATS:
                handle_client_stats(payload, *conn);
                break;

            case MsgType::SOLUTION_REPORT:
                handle_solution_report(payload, *conn);
                break;

            case MsgType::PING:
                send_message(client_fd, MsgType::PONG);
                break;

            default:
                fprintf(stderr, "[SERVER] Unknown message type 0x%04x from client %u\n",
                        header.type, conn->client_id);
                break;
        }
    }

cleanup:
    close_socket(client_fd);
    conn->fd = -1;

    // Remove from client list
    {
        std::lock_guard<std::mutex> guard(clients_mutex_);
        clients_.erase(std::remove(clients_.begin(), clients_.end(), conn), clients_.end());
    }
    delete conn;
}

// ============================================================================
// Handle CLIENT_HELLO
// ============================================================================
bool LightspeedServer::handle_client_hello(int fd, const std::vector<uint8_t>& payload,
                                            ClientConnection& conn) {
    if (payload.size() < sizeof(PayloadClientHello)) return false;
    const auto* hello = (const PayloadClientHello*)payload.data();

    if (hello->protocol_version != NET_PROTOCOL_VERSION) {
        fprintf(stderr, "[SERVER] Client protocol version mismatch: %u vs %u\n",
                hello->protocol_version, NET_PROTOCOL_VERSION);
        return false;
    }

    if (strncmp(hello->version, LIGHTSPEED_VERSION, sizeof(hello->version)) != 0) {
        fprintf(stderr, "[SERVER] Client solver version mismatch: client=%.15s server=%s — rejected\n",
                hello->version, LIGHTSPEED_VERSION);
        return false;
    }

    conn.client_id = next_client_id_.fetch_add(1);
    conn.num_gpus = hello->num_gpus;
    strncpy(conn.hostname, hello->hostname, sizeof(conn.hostname) - 1);

    fprintf(stderr, "[SERVER] Client %u connected: %s (%u GPUs)\n",
            conn.client_id, conn.hostname, conn.num_gpus);

    // Send SERVER_CONFIG
    PayloadServerConfig cfg = {};
    cfg.client_id = conn.client_id;
    cfg.range_start = config_.range_start;
    cfg.range_end = config_.range_end;
    strncpy(cfg.public_key_hex, config_.public_key_hex.c_str(),
            sizeof(cfg.public_key_hex) - 1);
    cfg.dp_modulus = config_.dp_modulus;
    cfg.max_hops = (uint32_t)config_.max_hops;
    cfg.jump_table_size = (uint32_t)config_.jump_table_size;
    cfg.jump_table_seed = config_.jump_table_seed;
    cfg.kangaroos_per_thread = (uint32_t)config_.kangaroos_per_thread;
    cfg.steps_per_cycle = (uint32_t)config_.steps_per_cycle;
    cfg.dp_check_interval = (uint32_t)config_.dp_check_interval;
    cfg.checkpoint_interval = (uint32_t)config_.checkpoint_interval;
    cfg.dp_overhead_target = config_.dp_overhead_target;

    return send_message(fd, MsgType::SERVER_CONFIG, &cfg, sizeof(cfg));
}

// ============================================================================
// Handle CLIENT_READY
// ============================================================================
bool LightspeedServer::handle_client_ready(int fd, const std::vector<uint8_t>& payload,
                                            ClientConnection& conn) {
    if (payload.size() < sizeof(PayloadClientReady)) return false;
    const auto* ready = (const PayloadClientReady*)payload.data();

    conn.total_kangaroos = ready->total_kangaroos;
    conn.num_tame = ready->num_tame;
    conn.num_wild = ready->num_wild;
    conn.ready = true;

    fprintf(stderr, "[SERVER] Client %u ready: %u kangaroos (tame=%u wild=%u)\n",
            conn.client_id, conn.total_kangaroos, conn.num_tame, conn.num_wild);
    return true;
}

// ============================================================================
// Handle DP_BATCH — push to MPSC queue for inserter thread
// ============================================================================
bool LightspeedServer::handle_dp_batch(int fd, const std::vector<uint8_t>& payload,
                                        ClientConnection& conn) {
    if (payload.size() < sizeof(PayloadDPBatchHeader)) return false;
    const auto* hdr = (const PayloadDPBatchHeader*)payload.data();

    size_t expected = sizeof(PayloadDPBatchHeader) + (size_t)hdr->count * sizeof(DPExportNetEntry);
    if (payload.size() < expected) {
        fprintf(stderr, "[SERVER] DP_BATCH truncated: expected %zu got %zu\n",
                expected, payload.size());
        return false;
    }

    // Build batch
    DPBatch batch;
    batch.client_id = hdr->client_id;
    batch.round = hdr->round;
    batch.entries.resize(hdr->count);
    memcpy(batch.entries.data(),
           payload.data() + sizeof(PayloadDPBatchHeader),
           (size_t)hdr->count * sizeof(DPExportNetEntry));

    total_dps_received_.fetch_add(hdr->count, std::memory_order_relaxed);
    total_batches_received_.fetch_add(1, std::memory_order_relaxed);

    // Push to queue
    {
        std::lock_guard<std::mutex> guard(queue_mutex_);
        dp_queue_.push(std::move(batch));
    }
    queue_cv_.notify_one();

    // Send ACK
    PayloadDPBatchAck ack = {};
    ack.accepted = hdr->count;
    ack.collisions = (uint32_t)hash_table_->total_collisions.load();
    ack.total_dps = (uint32_t)hash_table_->size();
    return send_message(fd, MsgType::DP_BATCH_ACK, &ack, sizeof(ack));
}

// ============================================================================
// Handle SOLUTION_REPORT — a client solved locally (intra-GPU collision).
// The key is verified against the public key before anyone is told to stop.
// ============================================================================
bool LightspeedServer::handle_solution_report(const std::vector<uint8_t>& payload,
                                               ClientConnection& conn) {
    if (payload.size() < sizeof(PayloadSolution)) return false;
    const auto* sol = (const PayloadSolution*)payload.data();
    if (!resolver_verify_key(sol->private_key)) {
        fprintf(stderr, "[SERVER] Client %u reported a key that does NOT verify — ignored\n",
                conn.client_id);
        return true;
    }
    if (solution_found_.exchange(true)) return true;
    solution_key_ = sol->private_key;
    solving_client_id_ = conn.client_id;
    fprintf(stderr, "\n[SERVER] *** SOLUTION FOUND (reported by client %u, verified) ***\n", conn.client_id);
    fprintf(stderr, "[SERVER] Private Key: 0x%s\n", uint256_to_hex(sol->private_key).c_str());
    save_success(sol->private_key);
    broadcast_solution(sol->private_key, conn.client_id);
    queue_cv_.notify_all();
    return true;
}

// ============================================================================
// Handle CLIENT_STATS
// ============================================================================
bool LightspeedServer::handle_client_stats(const std::vector<uint8_t>& payload,
                                            ClientConnection& conn) {
    if (payload.size() < sizeof(PayloadClientStats)) return false;
    const auto* stats = (const PayloadClientStats*)payload.data();

    conn.total_hops = stats->total_hops;
    conn.hops_per_sec = stats->hops_per_sec;
    conn.round = stats->round;
    return true;
}

// ============================================================================
// Inserter thread — single writer to hash table
// Pops batches from MPSC queue and inserts with GLV 3x lookup
// ============================================================================
void LightspeedServer::inserter_thread() {
    uint64_t local_inserts = 0;
    uint64_t local_collisions = 0;

    while (running_.load() && !solution_found_.load()) {
        DPBatch batch;

        // Wait for batch
        {
            std::unique_lock<std::mutex> lock(queue_mutex_);
            queue_cv_.wait_for(lock, std::chrono::milliseconds(100), [&]{
                return !dp_queue_.empty() || !running_.load() || solution_found_.load();
            });
            if (dp_queue_.empty()) continue;
            batch = std::move(dp_queue_.front());
            dp_queue_.pop();
        }

        // Process batch
        for (const auto& dp : batch.entries) {
            CollisionInfo info;
            bool collision = hash_table_->insert_and_check(dp, info);
            local_inserts++;

            if (collision) {
                local_collisions++;

                // Try to resolve
                ResolverResult result = resolve_collision(info);
                if (result.found) {
                    if (solution_found_.exchange(true)) return;
                    solution_found_.store(true);
                    solution_key_ = result.private_key;
                    solving_client_id_ = batch.client_id;

                    fprintf(stderr, "\n[SERVER] *** SOLUTION FOUND! ***\n");
                    fprintf(stderr, "[SERVER] Private Key: 0x%s\n",
                            uint256_to_hex(result.private_key).c_str());
                    fprintf(stderr, "[SERVER] Formula: %s\n", result.formula_name.c_str());
                    fprintf(stderr, "[SERVER] Triggered by client %u\n", batch.client_id);

                    save_success(result.private_key);
                    broadcast_solution(result.private_key, batch.client_id);

                    // Wake up everything
                    queue_cv_.notify_all();
                    return;
                }
                // False positive — continue
            }
        }
    }

    fprintf(stderr, "[INSERTER] Exiting: processed %lu inserts, %lu collisions\n",
            (unsigned long)local_inserts, (unsigned long)local_collisions);
}

// ============================================================================
// Stats thread — periodic dashboard
// ============================================================================
void LightspeedServer::stats_thread() {
    while (running_.load() && !solution_found_.load()) {
        for (int i = 0; i < 10 && running_.load() && !solution_found_.load(); i++)
            std::this_thread::sleep_for(std::chrono::seconds(1));
        if (!running_.load() || solution_found_.load()) break;

        auto now = std::chrono::steady_clock::now();
        double elapsed = std::chrono::duration<double>(now - start_time_).count();

        uint64_t total_dps = total_dps_received_.load();
        uint64_t total_batches = total_batches_received_.load();
        size_t ht_size = hash_table_->size();
        double fill = 100.0 * (double)ht_size / (double)config_.hash_capacity;

        // Aggregate client stats
        double agg_hops = 0;
        double agg_speed = 0;
        int n_clients = 0;
        {
            std::lock_guard<std::mutex> guard(clients_mutex_);
            for (const auto* c : clients_) {
                if (c->ready) {
                    agg_hops += c->total_hops;
                    agg_speed += c->hops_per_sec;
                    n_clients++;
                }
            }
        }

        fprintf(stderr, "\n"
                "╔══════════════════════════════════════════════════════════════╗\n"
                "║  LIGHTSPEED SERVER                       Elapsed: %6.0fs  ║\n"
                "╠══════════════════════════════════════════════════════════════╣\n"
                "║  Clients: %-3d   DPs received: %-12lu  Batches: %-8lu ║\n"
                "║  Hash table: %zu / %zu (%.1f%%)%*s║\n"
                "║  Inserts: %-12lu  Collisions: %-8lu  Dropped: %-7lu ║\n"
                "║  Aggregate speed: %.1f MH/s   Total hops: %.2e%*s║\n"
                "║  DP rate: %.1f K/s%*s║\n"
                "╚══════════════════════════════════════════════════════════════╝\n",
                elapsed,
                n_clients,
                (unsigned long)total_dps,
                (unsigned long)total_batches,
                ht_size, config_.hash_capacity, fill,
                (int)(60 - 40 - (int)std::to_string(ht_size).size() - (int)std::to_string(config_.hash_capacity).size()), "",
                (unsigned long)hash_table_->total_inserts.load(),
                (unsigned long)hash_table_->total_collisions.load(),
                (unsigned long)hash_table_->total_dropped.load(),
                agg_speed / 1e6, agg_hops,
                (int)(60 - 50), "",
                (elapsed > 0) ? total_dps / elapsed / 1000.0 : 0.0,
                (int)(60 - 20), "");
    }
}

// ============================================================================
// Checkpoint thread — periodic save of hash table
// ============================================================================
void LightspeedServer::checkpoint_thread() {
    if (config_.checkpoint_interval <= 0) return;

    std::string ckpt_path = "lightspeed_server.ckpt";

    while (running_.load() && !solution_found_.load()) {
        for (int i = 0; i < config_.checkpoint_interval && running_.load() && !solution_found_.load(); i++)
            std::this_thread::sleep_for(std::chrono::seconds(1));
        if (!running_.load() || solution_found_.load()) break;

        hash_table_->save_checkpoint(ckpt_path);
    }
}

// ============================================================================
// Broadcast solution to all clients
// ============================================================================
void LightspeedServer::broadcast_solution(const uint256_t& private_key,
                                           uint32_t solving_client_id) {
    PayloadSolution sol = {};
    sol.private_key = private_key;
    sol.solving_client_id = solving_client_id;

    std::lock_guard<std::mutex> guard(clients_mutex_);
    for (auto* conn : clients_) {
        if (conn->fd >= 0) {
            send_message(conn->fd, MsgType::SOLUTION_FOUND, &sol, sizeof(sol));
        }
    }
}

// ============================================================================
// Save success to file
// ============================================================================
void LightspeedServer::save_success(const uint256_t& private_key) {
    FILE* fout = fopen("success_server.txt", "w");
    if (fout) {
        fprintf(fout, "Private Key: 0x%s\n", uint256_to_hex(private_key).c_str());
        fprintf(fout, "Public Key:  %s\n", config_.public_key_hex.c_str());
        fprintf(fout, "Total DPs:   %lu\n", (unsigned long)total_dps_received_.load());
        fprintf(fout, "Hash table:  %zu / %zu\n", hash_table_->size(), config_.hash_capacity);
        fclose(fout);
        fprintf(stderr, "[SERVER] Key saved to success_server.txt\n");
    }

    // Remove checkpoint (solution found)
    std::remove("lightspeed_server.ckpt");
}
