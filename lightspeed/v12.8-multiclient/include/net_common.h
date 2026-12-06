#pragma once
#ifndef NET_COMMON_H
#define NET_COMMON_H

#include "net_protocol.h"
#include <string>
#include <vector>
#include <cstdint>

// ============================================================================
// TCP socket helpers for both server and client
// ============================================================================

// Create a listening socket on the given port. Returns fd or -1 on error.
int tcp_listen(uint16_t port, int backlog = 128);

// Connect to host:port. Returns fd or -1 on error.
// Blocks until connected or timeout_sec expires.
int tcp_connect(const std::string& host, uint16_t port, int timeout_sec = 10);

// Send exactly `len` bytes. Returns true on success, false on error/disconnect.
bool send_exact(int fd, const void* buf, size_t len);

// Receive exactly `len` bytes. Returns true on success, false on error/disconnect.
bool recv_exact(int fd, void* buf, size_t len);

// Send a message (header + payload). Computes CRC32 automatically.
// Returns true on success.
bool send_message(int fd, MsgType type, const void* payload = nullptr,
                  uint32_t payload_len = 0);

// Send a message with a pre-built payload vector.
bool send_message(int fd, MsgType type, const std::vector<uint8_t>& payload);

// Receive a message. Fills header and payload buffer.
// Returns true on success. payload is resized to header.payload_len.
// Validates magic and CRC32. Returns false on invalid message.
bool recv_message(int fd, MsgHeader& header, std::vector<uint8_t>& payload);

// Parse "host:port" string. Returns true on success.
bool parse_address(const std::string& addr, std::string& host, uint16_t& port);

// Set TCP_NODELAY and SO_KEEPALIVE on socket.
void configure_socket(int fd);

// Close a socket safely.
void close_socket(int fd);

#endif // NET_COMMON_H
