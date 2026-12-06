#include "net_common.h"

#include <sys/socket.h>
#include <sys/types.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <unistd.h>
#include <fcntl.h>
#include <poll.h>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <algorithm>

// ============================================================================
// tcp_listen — create and bind a listening socket
// ============================================================================
int tcp_listen(uint16_t port, int backlog) {
    int fd = socket(AF_INET6, SOCK_STREAM, 0);
    if (fd < 0) {
        // Fallback to IPv4
        fd = socket(AF_INET, SOCK_STREAM, 0);
        if (fd < 0) {
            perror("[NET] socket");
            return -1;
        }

        int opt = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

        struct sockaddr_in addr4 = {};
        addr4.sin_family = AF_INET;
        addr4.sin_port = htons(port);
        addr4.sin_addr.s_addr = INADDR_ANY;

        if (bind(fd, (struct sockaddr*)&addr4, sizeof(addr4)) < 0) {
            perror("[NET] bind");
            close(fd);
            return -1;
        }
    } else {
        int opt = 1;
        setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

        // Allow dual-stack (IPv4 + IPv6)
        int off = 0;
        setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &off, sizeof(off));

        struct sockaddr_in6 addr6 = {};
        addr6.sin6_family = AF_INET6;
        addr6.sin6_port = htons(port);
        addr6.sin6_addr = in6addr_any;

        if (bind(fd, (struct sockaddr*)&addr6, sizeof(addr6)) < 0) {
            perror("[NET] bind");
            close(fd);
            return -1;
        }
    }

    if (listen(fd, backlog) < 0) {
        perror("[NET] listen");
        close(fd);
        return -1;
    }

    configure_socket(fd);
    return fd;
}

// ============================================================================
// tcp_connect — connect to host:port with timeout
// ============================================================================
int tcp_connect(const std::string& host, uint16_t port, int timeout_sec) {
    struct addrinfo hints = {};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    char port_str[8];
    snprintf(port_str, sizeof(port_str), "%u", port);

    struct addrinfo* res = nullptr;
    int rc = getaddrinfo(host.c_str(), port_str, &hints, &res);
    if (rc != 0) {
        fprintf(stderr, "[NET] getaddrinfo(%s:%u): %s\n", host.c_str(), port, gai_strerror(rc));
        return -1;
    }

    int fd = -1;
    for (struct addrinfo* p = res; p; p = p->ai_next) {
        fd = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (fd < 0) continue;

        // Set non-blocking for connect timeout
        int flags = fcntl(fd, F_GETFL, 0);
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);

        rc = connect(fd, p->ai_addr, p->ai_addrlen);
        if (rc == 0) {
            // Connected immediately
            fcntl(fd, F_SETFL, flags);  // restore blocking
            break;
        }
        if (errno != EINPROGRESS) {
            close(fd);
            fd = -1;
            continue;
        }

        // Wait for connection with timeout
        struct pollfd pfd = {fd, POLLOUT, 0};
        rc = poll(&pfd, 1, timeout_sec * 1000);
        if (rc <= 0) {
            close(fd);
            fd = -1;
            continue;
        }

        // Check for connection error
        int err = 0;
        socklen_t errlen = sizeof(err);
        getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &errlen);
        if (err != 0) {
            close(fd);
            fd = -1;
            continue;
        }

        // Restore blocking mode
        fcntl(fd, F_SETFL, flags);
        break;
    }

    freeaddrinfo(res);

    if (fd >= 0) {
        configure_socket(fd);
    }
    return fd;
}

// ============================================================================
// send_exact — send all bytes, retrying on partial writes
// ============================================================================
bool send_exact(int fd, const void* buf, size_t len) {
    const uint8_t* p = (const uint8_t*)buf;
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, p + sent, len - sent, MSG_NOSIGNAL);
        if (n <= 0) {
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            return false;
        }
        sent += (size_t)n;
    }
    return true;
}

// ============================================================================
// recv_exact — receive all bytes, retrying on partial reads
// ============================================================================
bool recv_exact(int fd, void* buf, size_t len) {
    uint8_t* p = (uint8_t*)buf;
    size_t received = 0;
    while (received < len) {
        ssize_t n = recv(fd, p + received, len - received, 0);
        if (n <= 0) {
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            return false;
        }
        received += (size_t)n;
    }
    return true;
}

// ============================================================================
// send_message — header + payload
// ============================================================================
bool send_message(int fd, MsgType type, const void* payload, uint32_t payload_len) {
    MsgHeader h = make_header(type, payload_len, payload);
    if (!send_exact(fd, &h, sizeof(h))) return false;
    if (payload_len > 0 && payload) {
        if (!send_exact(fd, payload, payload_len)) return false;
    }
    return true;
}

bool send_message(int fd, MsgType type, const std::vector<uint8_t>& payload) {
    return send_message(fd, type, payload.data(), (uint32_t)payload.size());
}

// ============================================================================
// recv_message — header + payload with validation
// ============================================================================
bool recv_message(int fd, MsgHeader& header, std::vector<uint8_t>& payload) {
    if (!recv_exact(fd, &header, sizeof(header))) return false;

    if (!validate_header(header)) {
        fprintf(stderr, "[NET] Invalid magic in header\n");
        return false;
    }

    // Sanity check payload size (max 256 MB)
    if (header.payload_len > 256 * 1024 * 1024) {
        fprintf(stderr, "[NET] Payload too large: %u bytes\n", header.payload_len);
        return false;
    }

    payload.resize(header.payload_len);
    if (header.payload_len > 0) {
        if (!recv_exact(fd, payload.data(), header.payload_len)) return false;

        // Verify CRC32
        uint32_t computed = net_crc32(payload.data(), payload.size());
        if (computed != header.crc32) {
            fprintf(stderr, "[NET] CRC32 mismatch: expected 0x%08x got 0x%08x\n",
                    header.crc32, computed);
            return false;
        }
    }

    return true;
}

// ============================================================================
// parse_address — "host:port" → host + port
// ============================================================================
bool parse_address(const std::string& addr, std::string& host, uint16_t& port) {
    // Handle IPv6 [host]:port format
    if (!addr.empty() && addr[0] == '[') {
        size_t close = addr.find(']');
        if (close == std::string::npos) return false;
        host = addr.substr(1, close - 1);
        if (close + 1 < addr.size() && addr[close + 1] == ':') {
            port = (uint16_t)std::stoi(addr.substr(close + 2));
        } else {
            port = NET_DEFAULT_PORT;
        }
        return true;
    }

    // Standard host:port
    size_t colon = addr.rfind(':');
    if (colon == std::string::npos) {
        host = addr;
        port = NET_DEFAULT_PORT;
    } else {
        host = addr.substr(0, colon);
        port = (uint16_t)std::stoi(addr.substr(colon + 1));
    }
    return !host.empty();
}

// ============================================================================
// configure_socket — TCP_NODELAY + SO_KEEPALIVE
// ============================================================================
void configure_socket(int fd) {
    int opt = 1;
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &opt, sizeof(opt));
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &opt, sizeof(opt));

    // Set send/recv buffer sizes to 1 MB for throughput
    int bufsize = 1024 * 1024;
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &bufsize, sizeof(bufsize));
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &bufsize, sizeof(bufsize));
}

// ============================================================================
// close_socket
// ============================================================================
void close_socket(int fd) {
    if (fd >= 0) {
        shutdown(fd, SHUT_RDWR);
        close(fd);
    }
}
