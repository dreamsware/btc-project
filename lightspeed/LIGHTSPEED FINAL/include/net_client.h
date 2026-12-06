#pragma once
#ifndef NET_CLIENT_H
#define NET_CLIENT_H

#include "net_protocol.h"
#include "net_types.h"
#include "unified_types.h"

#include <string>
#include <vector>
#include <mutex>
#include <atomic>
#include <chrono>

// ============================================================================
// NetClient — client-side network module
//
// Usage:
//   1. NetClient client;
//   2. client.connect_to_server("192.168.1.100", 19800);
//   3. client.handshake(num_gpus, hostname);
//   4. // GPU init using config from server
//   5. client.send_ready(kangaroo_counts);
//   6. // In main loop:
//   7.   client.send_dp_batch(dps);
//   8.   if (client.solution_found()) { key = client.get_solution(); }
//   9.   client.send_stats(hops, speed, round);
// ============================================================================
class NetClient {
public:
    NetClient();
    ~NetClient();

    // Connect to server. Returns true on success.
    bool connect_to_server(const std::string& host, uint16_t port, int timeout_sec = 10);

    // Perform handshake. Sends CLIENT_HELLO, receives SERVER_CONFIG.
    // Returns true on success. Fills server_config with received parameters.
    bool handshake(int num_gpus, const char* hostname);

    // Send CLIENT_READY after GPU initialization.
    bool send_ready(uint32_t total_kangaroos, uint32_t num_tame, uint32_t num_wild);

    // Send a batch of DPs. Returns true on success.
    // Receives DP_BATCH_ACK synchronously.
    bool send_dp_batch(const std::vector<DPExportNetEntry>& dps, uint32_t round);

    // Send client stats. Fire-and-forget (no response expected).
    bool send_stats(double total_hops, double hops_per_sec, uint32_t round, uint32_t num_gpus);

    // Check if solution has been received from server.
    // Polls the socket first, so a broadcast is seen even when no DP is being sent.
    bool solution_found() { check_for_solution(); return solution_found_.load(); }

    // Tell the server we solved locally. It verifies the key and broadcasts.
    bool report_solution(const uint256_t& key);

    // Get the solution private key (valid only if solution_found() == true).
    uint256_t get_solution() const { return solution_key_; }

    // Check if connected.
    bool is_connected() const { return fd_ >= 0; }

    // Disconnect gracefully.
    void disconnect();

    // Attempt reconnection with exponential backoff.
    // Returns true on success.
    bool reconnect();

    // Access server config (available after handshake)
    uint32_t get_client_id() const { return client_id_; }
    const PayloadServerConfig& get_server_config() const { return server_config_; }

    // Stats from last ACK
    uint32_t last_ack_accepted() const { return last_ack_.accepted; }
    uint32_t last_ack_collisions() const { return last_ack_.collisions; }
    uint32_t last_ack_total_dps() const { return last_ack_.total_dps; }

private:
    // Check for async solution notification (non-blocking peek)
    void check_for_solution();

    int fd_ = -1;
    std::string host_;
    uint16_t port_ = 0;
    uint32_t client_id_ = 0;
    int num_gpus_ = 0;
    char hostname_[64] = {};

    PayloadServerConfig server_config_ = {};
    PayloadDPBatchAck last_ack_ = {};

    std::atomic<bool> solution_found_{false};
    uint256_t solution_key_ = {};

    // Reconnection state
    int reconnect_attempts_ = 0;
    static constexpr int MAX_RECONNECT_ATTEMPTS = 20;
    static constexpr int BASE_BACKOFF_MS = 1000;
    static constexpr int MAX_BACKOFF_MS = 60000;

    std::mutex send_mutex_;  // serialize sends from multiple GPU threads
};

#endif // NET_CLIENT_H
