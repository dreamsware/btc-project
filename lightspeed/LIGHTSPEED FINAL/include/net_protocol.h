#pragma once
#ifndef NET_PROTOCOL_H
#define NET_PROTOCOL_H

#include "unified_types.h"
#include "net_types.h"
#include <cstdint>
#include <cstring>

// ============================================================================
// Message Types
// ============================================================================
enum class MsgType : uint16_t {
    // Handshake
    CLIENT_HELLO    = 0x01,
    SERVER_CONFIG   = 0x02,
    CLIENT_READY    = 0x03,

    // DP streaming
    DP_BATCH        = 0x10,
    DP_BATCH_ACK    = 0x11,

    // Stats
    CLIENT_STATS    = 0x20,

    // Control
    SOLUTION_FOUND  = 0x30,
    SERVER_SHUTDOWN = 0x31,
    SOLUTION_REPORT = 0x32,   // client -> server: solved locally, verify and broadcast
    PING            = 0x40,
    PONG            = 0x41,
};

// ============================================================================
// Message Header — 16 bytes, precedes every message
// ============================================================================
struct __attribute__((packed)) MsgHeader {
    char     magic[4];      // "LSNW"
    uint16_t type;          // MsgType
    uint16_t flags;         // reserved
    uint32_t payload_len;   // bytes after header
    uint32_t crc32;         // CRC32 of payload (0 if no payload)
};
static_assert(sizeof(MsgHeader) == 16, "MsgHeader must be 16 bytes");

static constexpr char NET_MAGIC[4] = {'L', 'S', 'N', 'W'};

// ============================================================================
// CRC32 (Castagnoli / CRC-32C — fast software implementation)
// ============================================================================
static inline uint32_t net_crc32(const void* data, size_t len) {
    const uint8_t* p = (const uint8_t*)data;
    uint32_t crc = 0xFFFFFFFF;
    for (size_t i = 0; i < len; i++) {
        crc ^= p[i];
        for (int j = 0; j < 8; j++) {
            crc = (crc >> 1) ^ (0x82F63B78 & -(crc & 1));
        }
    }
    return ~crc;
}

// ============================================================================
// Payload: CLIENT_HELLO (client → server)
// ============================================================================
struct __attribute__((packed)) PayloadClientHello {
    uint32_t protocol_version;      // NET_PROTOCOL_VERSION
    uint32_t num_gpus;              // GPU count on this client
    char     hostname[64];          // null-terminated hostname
    char     version[16];           // LIGHTSPEED_VERSION: server rejects a mismatch
};

// ============================================================================
// Payload: SERVER_CONFIG (server → client)
// ============================================================================
struct __attribute__((packed)) PayloadServerConfig {
    uint32_t client_id;             // assigned client ID (1-based)
    uint256_t range_start;          // search range
    uint256_t range_end;
    char     public_key_hex[136];   // null-terminated (max 130 chars + padding)
    uint64_t dp_modulus;
    uint32_t max_hops;
    uint32_t jump_table_size;
    uint64_t jump_table_seed;
    uint32_t kangaroos_per_thread;
    uint32_t steps_per_cycle;
    uint32_t dp_check_interval;
    uint32_t checkpoint_interval;
    double   dp_overhead_target;
};

// ============================================================================
// Payload: CLIENT_READY (client → server)
// ============================================================================
struct __attribute__((packed)) PayloadClientReady {
    uint32_t client_id;
    uint32_t num_gpus;              // actual GPU count (may differ from hello)
    uint32_t total_kangaroos;       // actual kangaroo count after VRAM sizing
    uint32_t num_tame;
    uint32_t num_wild;
};

// ============================================================================
// Payload: DP_BATCH (client → server)
// Variable-length: header + count × DPExportNetEntry
// ============================================================================
struct __attribute__((packed)) PayloadDPBatchHeader {
    uint32_t client_id;
    uint32_t count;                 // number of DPExportNetEntry following
    uint32_t round;                 // client round number
    uint32_t _pad;
};

// ============================================================================
// Payload: DP_BATCH_ACK (server → client)
// ============================================================================
struct __attribute__((packed)) PayloadDPBatchAck {
    uint32_t accepted;              // DPs accepted
    uint32_t collisions;            // cross-type collisions found this batch
    uint32_t total_dps;             // total DPs in server hash table
    uint32_t _pad;
};

// ============================================================================
// Payload: CLIENT_STATS (client → server)
// ============================================================================
struct __attribute__((packed)) PayloadClientStats {
    uint32_t client_id;
    uint32_t round;
    double   total_hops;
    double   hops_per_sec;
    uint32_t num_gpus;
    uint32_t _pad;
};

// ============================================================================
// Payload: SOLUTION_FOUND (server → client, broadcast)
// ============================================================================
struct __attribute__((packed)) PayloadSolution {
    uint256_t private_key;          // 32 bytes — the answer
    uint32_t  solving_client_id;    // which client's DP triggered the solution
    uint32_t  _pad;
};

// ============================================================================
// Helper: build a header
// ============================================================================
static inline MsgHeader make_header(MsgType type, uint32_t payload_len,
                                     const void* payload = nullptr) {
    MsgHeader h;
    memcpy(h.magic, NET_MAGIC, 4);
    h.type = (uint16_t)type;
    h.flags = 0;
    h.payload_len = payload_len;
    h.crc32 = (payload && payload_len > 0) ? net_crc32(payload, payload_len) : 0;
    return h;
}

// ============================================================================
// Helper: validate header magic
// ============================================================================
static inline bool validate_header(const MsgHeader& h) {
    return memcmp(h.magic, NET_MAGIC, 4) == 0;
}

#endif // NET_PROTOCOL_H
