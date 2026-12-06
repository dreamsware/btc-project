#include "net_server.h"
#include "cpu_uint256_math.h"
#include "hex_utils.h"
#include "uint256_utils.h"
#include "server_util.h"

#include <iostream>
#include <csignal>
#include <cstdlib>
#include <unistd.h>

// ============================================================================
// Global server pointer for signal handler
// ============================================================================
static LightspeedServer* g_server = nullptr;

static void signal_handler(int sig) {
    fprintf(stderr, "\n[SERVER] Caught signal %d, shutting down...\n", sig);
    if (g_server) g_server->shutdown();
}

// ============================================================================
// Banner
// ============================================================================
static const char* SERVER_BANNER = R"BANNER(
·  ★    ·        ·    ★   ·       ·         ★       ·    ·       ★    ·        ·    ★   ·       ·    · ★
▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄▄
█                                                                                                      █
█  ── ─── ═══▶  █     █ █████ █  █ █████ ████ ████▄ █████ █████ █████ ████▄  ◀═══ ─── ── ─  ·  ★  ·  █
█  ── ─── ═══▶  █     █ █     █  █   █   █    █   █ █     █     █     █   █  ◀═══ ─── ── ─     ·      █
█  ── ─── ═══▶  █     █ █ ███ ████   █   ████ ████▄ ████  ████  ████  █   █  ◀═══ ─── ── ─  ★    ·   █
█  ── ─── ═══▶  █     █ █   █ █  █   █      █ █     █     █     █     █   █  ◀═══ ─── ── ─   ·        █
█  ── ─── ═══▶  █████ █ █████ █  █   █   ████ █     █████ █████ █████ ████▄  ◀═══ ─── ── ─  ·  ★  ·  █
█                                                                                                      █
█                              ═══════  S E R V E R  ═══════                                           █
█                                                                                                      █
▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀▀
·  ★    ·        ·    ★   ·       ·         ★       ·    ·       ★    ·        ·    ★   ·       ·    · ★
)BANNER";

// ============================================================================
// Main
// ============================================================================
int main(int argc, char* argv[]) {
    if (isatty(1)) { if (system("clear && printf \"\033[3J\"")) {} }
    std::cout << "\033[38;5;46m" << SERVER_BANNER << "\033[0m" << std::flush;

    if (argc < 2) {
        std::cerr << "Usage: " << argv[0] << " <server_config.txt>" << std::endl;
        std::cerr << std::endl;
        std::cerr << "Example server_config.txt:" << std::endl;
        std::cerr << "  START_RANGE=0x8000000000" << std::endl;
        std::cerr << "  END_RANGE=0xFFFFFFFFFF" << std::endl;
        std::cerr << "  PUBLIC_KEY=02..." << std::endl;
        std::cerr << "  SERVER_PORT=19800" << std::endl;
        std::cerr << "  SERVER_HASH_CAPACITY=0" << std::endl;
        std::cerr << "  CHECKPOINT_INTERVAL=300" << std::endl;
        std::cerr << "  JUMP_TABLE_SIZE=256" << std::endl;
        std::cerr << "  JUMP_TABLE_SEED=12345" << std::endl;
        std::cerr << "  DP_MODULUS=0" << std::endl;
        std::cerr << "  MAX_HOPS=8192" << std::endl;
        std::cerr << "  KANGAROOS_PER_THREAD=16" << std::endl;
        std::cerr << "  MAX_CLIENTS=1000" << std::endl;
        return 1;
    }

    try {
        ServerConfig config = parse_server_config(argv[1]);

        fprintf(stderr, "[SERVER] Configuration loaded:\n");
        fprintf(stderr, "  Range: 0x%s - 0x%s\n",
                uint256_to_hex(config.range_start).c_str(),
                uint256_to_hex(config.range_end).c_str());
        fprintf(stderr, "  Public Key: %s\n", config.public_key_hex.c_str());
        fprintf(stderr, "  Port: %u\n", config.port);
        fprintf(stderr, "  Hash capacity: %zu%s\n", config.hash_capacity,
                config.hash_capacity == 0 ? " (auto)" : "");
        fprintf(stderr, "  DP modulus: %lu%s\n", (unsigned long)config.dp_modulus,
                config.dp_modulus == 0 ? " (auto)" : "");
        fprintf(stderr, "  Max hops: %d\n", config.max_hops);
        fprintf(stderr, "  Jump table: size=%d seed=%lu\n",
                config.jump_table_size, (unsigned long)config.jump_table_seed);
        fprintf(stderr, "  Checkpoint interval: %ds\n", config.checkpoint_interval);
        fprintf(stderr, "  Max clients: %d\n", config.max_clients);

        LightspeedServer server(config);
        g_server = &server;

        // Install signal handlers for graceful shutdown
        signal(SIGINT, signal_handler);
        signal(SIGTERM, signal_handler);

        server.run();

        g_server = nullptr;

    } catch (const std::exception& e) {
        fprintf(stderr, "[SERVER] FATAL: %s\n", e.what());
        return 1;
    }

    return 0;
}
