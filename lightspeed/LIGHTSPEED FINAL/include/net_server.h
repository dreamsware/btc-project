#pragma once
#ifndef NET_SERVER_H
#define NET_SERVER_H

#include "net_protocol.h"
#include "net_types.h"
#include "server_hash_table.h"
#include "server_resolver.h"
#include "unified_types.h"

#include <string>
#include <vector>
#include <thread>
#include <mutex>
#include <atomic>
#include <queue>
#include <condition_variable>
#include <chrono>

// ============================================================================
// Server configuration (parsed from server_config.txt)
// ============================================================================
struct ServerConfig {
    uint256_t range_start;
    uint256_t range_end;
    std::string public_key_hex;
    uint16_t port = NET_DEFAULT_PORT;
    size_t   hash_capacity = 0;          // 0 = auto from range bits
    int      checkpoint_interval = 300;   // seconds
    int      jump_table_size = 256;
    uint64_t jump_table_seed = 12345;
    uint64_t dp_modulus = 0;             // 0 = auto
    int      max_hops = 8192;
    int      kangaroos_per_thread = 16;
    int      steps_per_cycle = 256;
    int      dp_check_interval = 32;
    double   dp_overhead_target = 0.25;
    int      max_clients = NET_MAX_CLIENTS;
};

// Parse server config from file
ServerConfig parse_server_config(const std::string& path);

// ============================================================================
// Client connection state (one per connected client)
// ============================================================================
struct ClientConnection {
    int       fd = -1;
    uint32_t  client_id = 0;
    char      hostname[64] = {};
    uint32_t  num_gpus = 0;
    uint32_t  total_kangaroos = 0;
    uint32_t  num_tame = 0;
    uint32_t  num_wild = 0;
    double    total_hops = 0;
    double    hops_per_sec = 0;
    uint32_t  round = 0;
    bool      ready = false;
    std::chrono::steady_clock::time_point last_activity;
    std::thread handler_thread;
};

// ============================================================================
// DP batch for the MPSC queue (from client handlers to inserter thread)
// ============================================================================
struct DPBatch {
    uint32_t client_id;
    uint32_t round;
    std::vector<DPExportNetEntry> entries;
};

// ============================================================================
// LightspeedServer — main server class
// ============================================================================
class LightspeedServer {
public:
    explicit LightspeedServer(const ServerConfig& config);
    ~LightspeedServer();

    // Start the server (blocks until solution found or shutdown)
    void run();

    // Signal shutdown
    void shutdown();

private:
    // Thread functions
    void listener_thread();
    void client_handler(int client_fd);
    void inserter_thread();
    void stats_thread();
    void checkpoint_thread();

    // Handle specific message types
    bool handle_client_hello(int fd, const std::vector<uint8_t>& payload,
                             ClientConnection& conn);
    bool handle_client_ready(int fd, const std::vector<uint8_t>& payload,
                             ClientConnection& conn);
    bool handle_dp_batch(int fd, const std::vector<uint8_t>& payload,
                         ClientConnection& conn);
    bool handle_client_stats(const std::vector<uint8_t>& payload,
                             ClientConnection& conn);
    bool handle_solution_report(const std::vector<uint8_t>& payload,
                                ClientConnection& conn);

    // Broadcast solution to all connected clients
    void broadcast_solution(const uint256_t& private_key, uint32_t solving_client_id);

    // Save success result to file
    void save_success(const uint256_t& private_key);

    ServerConfig config_;
    ServerHashTable* hash_table_ = nullptr;

    // Client management
    std::mutex clients_mutex_;
    std::vector<ClientConnection*> clients_;
    std::atomic<uint32_t> next_client_id_{1};

    // MPSC queue: client handlers → inserter
    std::mutex queue_mutex_;
    std::condition_variable queue_cv_;
    std::queue<DPBatch> dp_queue_;

    // Solution state
    std::atomic<bool> solution_found_{false};
    uint256_t solution_key_ = {};
    uint32_t solving_client_id_ = 0;

    // Shutdown flag
    std::atomic<bool> running_{false};
    int listen_fd_ = -1;

    // Stats
    std::atomic<uint64_t> total_dps_received_{0};
    std::atomic<uint64_t> total_batches_received_{0};
    std::chrono::steady_clock::time_point start_time_;

    // Mid key (computed from range)
    uint256_t mid_key_;
    int half_range_bits_ = 0;
};

#endif // NET_SERVER_H
