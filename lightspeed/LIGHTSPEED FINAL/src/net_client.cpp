#include "net_client.h"
#include "net_common.h"
#include "version.h"

#include <cstdio>
#include <cstring>
#include <algorithm>
#include <thread>
#include <chrono>
#include <poll.h>

// ============================================================================
// Constructor / Destructor
// ============================================================================
NetClient::NetClient() {}

NetClient::~NetClient() {
    disconnect();
}

// ============================================================================
// connect_to_server
// ============================================================================
bool NetClient::connect_to_server(const std::string& host, uint16_t port, int timeout_sec) {
    host_ = host;
    port_ = port;

    fd_ = tcp_connect(host, port, timeout_sec);
    if (fd_ < 0) {
        fprintf(stderr, "[NET_CLIENT] Failed to connect to %s:%u\n", host.c_str(), port);
        return false;
    }

    fprintf(stderr, "[NET_CLIENT] Connected to %s:%u\n", host.c_str(), port);
    reconnect_attempts_ = 0;
    return true;
}

// ============================================================================
// handshake — CLIENT_HELLO → SERVER_CONFIG
// ============================================================================
bool NetClient::handshake(int num_gpus, const char* hostname) {
    if (fd_ < 0) return false;

    num_gpus_ = num_gpus;
    strncpy(hostname_, hostname, sizeof(hostname_) - 1);

    // Send CLIENT_HELLO
    PayloadClientHello hello = {};
    hello.protocol_version = NET_PROTOCOL_VERSION;
    hello.num_gpus = (uint32_t)num_gpus;
    strncpy(hello.hostname, hostname, sizeof(hello.hostname) - 1);
    strncpy(hello.version, LIGHTSPEED_VERSION, sizeof(hello.version) - 1);

    if (!send_message(fd_, MsgType::CLIENT_HELLO, &hello, sizeof(hello))) {
        fprintf(stderr, "[NET_CLIENT] Failed to send CLIENT_HELLO\n");
        return false;
    }

    // Receive SERVER_CONFIG
    MsgHeader header;
    std::vector<uint8_t> payload;
    if (!recv_message(fd_, header, payload)) {
        fprintf(stderr, "[NET_CLIENT] Failed to receive SERVER_CONFIG\n");
        return false;
    }

    if ((MsgType)header.type != MsgType::SERVER_CONFIG) {
        fprintf(stderr, "[NET_CLIENT] Expected SERVER_CONFIG, got 0x%04x\n", header.type);
        return false;
    }

    if (payload.size() < sizeof(PayloadServerConfig)) {
        fprintf(stderr, "[NET_CLIENT] SERVER_CONFIG payload too small\n");
        return false;
    }

    memcpy(&server_config_, payload.data(), sizeof(PayloadServerConfig));
    client_id_ = server_config_.client_id;

    fprintf(stderr, "[NET_CLIENT] Handshake OK: client_id=%u\n", client_id_);
    fprintf(stderr, "[NET_CLIENT] Server config: dp_mod=%lu max_hops=%u jt_size=%u\n",
            (unsigned long)server_config_.dp_modulus,
            server_config_.max_hops,
            server_config_.jump_table_size);

    return true;
}

// ============================================================================
// send_ready — CLIENT_READY
// ============================================================================
bool NetClient::send_ready(uint32_t total_kangaroos, uint32_t num_tame, uint32_t num_wild) {
    if (fd_ < 0) return false;

    PayloadClientReady ready = {};
    ready.client_id = client_id_;
    ready.num_gpus = (uint32_t)num_gpus_;
    ready.total_kangaroos = total_kangaroos;
    ready.num_tame = num_tame;
    ready.num_wild = num_wild;

    if (!send_message(fd_, MsgType::CLIENT_READY, &ready, sizeof(ready))) {
        fprintf(stderr, "[NET_CLIENT] Failed to send CLIENT_READY\n");
        return false;
    }

    fprintf(stderr, "[NET_CLIENT] Sent READY: %u kangaroos (tame=%u wild=%u)\n",
            total_kangaroos, num_tame, num_wild);
    return true;
}

// ============================================================================
// send_dp_batch — DP_BATCH + receive DP_BATCH_ACK
// ============================================================================
bool NetClient::send_dp_batch(const std::vector<DPExportNetEntry>& dps, uint32_t round) {
    if (fd_ < 0 || dps.empty()) return false;

    std::lock_guard<std::mutex> guard(send_mutex_);

    // Build payload: header + entries
    PayloadDPBatchHeader batch_hdr = {};
    batch_hdr.client_id = client_id_;
    batch_hdr.count = (uint32_t)dps.size();
    batch_hdr.round = round;

    size_t payload_size = sizeof(batch_hdr) + dps.size() * sizeof(DPExportNetEntry);
    std::vector<uint8_t> payload(payload_size);
    memcpy(payload.data(), &batch_hdr, sizeof(batch_hdr));
    memcpy(payload.data() + sizeof(batch_hdr), dps.data(),
           dps.size() * sizeof(DPExportNetEntry));

    if (!send_message(fd_, MsgType::DP_BATCH, payload)) {
        fprintf(stderr, "[NET_CLIENT] Failed to send DP_BATCH (%zu entries)\n", dps.size());
        return false;
    }

    // Receive ACK (may also be SOLUTION_FOUND)
    MsgHeader header;
    std::vector<uint8_t> resp;
    if (!recv_message(fd_, header, resp)) {
        fprintf(stderr, "[NET_CLIENT] Failed to receive DP_BATCH_ACK\n");
        return false;
    }

    if ((MsgType)header.type == MsgType::SOLUTION_FOUND) {
        if (resp.size() >= sizeof(PayloadSolution)) {
            const auto* sol = (const PayloadSolution*)resp.data();
            solution_found_.store(true);
            solution_key_ = sol->private_key;
            fprintf(stderr, "[NET_CLIENT] *** SOLUTION received from server! ***\n");
        }
        return true;
    }

    if ((MsgType)header.type == MsgType::DP_BATCH_ACK) {
        if (resp.size() >= sizeof(PayloadDPBatchAck)) {
            memcpy(&last_ack_, resp.data(), sizeof(PayloadDPBatchAck));
        }
    }

    return true;
}

// ============================================================================
// report_solution — SOLUTION_REPORT (client solved locally)
// ============================================================================
bool NetClient::report_solution(const uint256_t& key) {
    if (fd_ < 0) return false;
    PayloadSolution sol = {};
    sol.private_key = key;
    sol.solving_client_id = client_id_;
    std::lock_guard<std::mutex> guard(send_mutex_);
    return send_message(fd_, MsgType::SOLUTION_REPORT, &sol, sizeof(sol));
}

// ============================================================================
// send_stats — CLIENT_STATS (no response expected)
// ============================================================================
bool NetClient::send_stats(double total_hops, double hops_per_sec,
                            uint32_t round, uint32_t num_gpus) {
    if (fd_ < 0) return false;

    PayloadClientStats stats = {};
    stats.client_id = client_id_;
    stats.round = round;
    stats.total_hops = total_hops;
    stats.hops_per_sec = hops_per_sec;
    stats.num_gpus = num_gpus;

    std::lock_guard<std::mutex> guard(send_mutex_);
    return send_message(fd_, MsgType::CLIENT_STATS, &stats, sizeof(stats));
}

// ============================================================================
// check_for_solution — non-blocking check for SOLUTION_FOUND message
// ============================================================================
void NetClient::check_for_solution() {
    if (fd_ < 0 || solution_found_.load()) return;

    struct pollfd pfd = {fd_, POLLIN, 0};
    int rc = poll(&pfd, 1, 0);  // non-blocking
    if (rc <= 0) return;

    if (pfd.revents & POLLIN) {
        MsgHeader header;
        std::vector<uint8_t> payload;

        // Peek at header without consuming if it's not SOLUTION_FOUND
        // Actually we need to consume — but in the main loop this is called
        // between send_dp_batch calls, so it's safe.
        if (recv_message(fd_, header, payload)) {
            if ((MsgType)header.type == MsgType::SOLUTION_FOUND) {
                if (payload.size() >= sizeof(PayloadSolution)) {
                    const auto* sol = (const PayloadSolution*)payload.data();
                    solution_found_.store(true);
                    solution_key_ = sol->private_key;
                    fprintf(stderr, "[NET_CLIENT] *** SOLUTION received from server! ***\n");
                }
            }
        }
    }
}

// ============================================================================
// disconnect
// ============================================================================
void NetClient::disconnect() {
    if (fd_ >= 0) {
        close_socket(fd_);
        fd_ = -1;
    }
}

// ============================================================================
// reconnect — exponential backoff
// ============================================================================
bool NetClient::reconnect() {
    disconnect();

    for (int attempt = 0; attempt < MAX_RECONNECT_ATTEMPTS; attempt++) {
        int backoff_ms = std::min(BASE_BACKOFF_MS * (1 << std::min(attempt, 6)),
                                  MAX_BACKOFF_MS);
        fprintf(stderr, "[NET_CLIENT] Reconnecting in %d ms (attempt %d/%d)...\n",
                backoff_ms, attempt + 1, MAX_RECONNECT_ATTEMPTS);

        std::this_thread::sleep_for(std::chrono::milliseconds(backoff_ms));

        if (connect_to_server(host_, port_, 10)) {
            // Re-handshake
            if (handshake(num_gpus_, hostname_)) {
                fprintf(stderr, "[NET_CLIENT] Reconnected successfully\n");
                return true;
            }
            disconnect();
        }
    }

    fprintf(stderr, "[NET_CLIENT] Failed to reconnect after %d attempts\n",
            MAX_RECONNECT_ATTEMPTS);
    return false;
}
