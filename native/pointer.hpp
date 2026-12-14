#pragma once
#include "stream.hpp"
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/random.h>
#include <unistd.h>
#include <array>
#include <bitset>
#include <poll.h>

// The two peers use their Tailscale addresses; this socket accepts only
// responses from the MacBook to a per-launch random subscription.
struct Pointer {
    int fd = -1;
    uint64_t key = 0;
    uint32_t sequence = 0, shape = 0, staging = 0;
    int x = -1, y = -1, w = 0, h = 0, hx = 0, hy = 0;
    bool ready = false, changed = true, newShape = false;
    std::bitset<36> parts;
    std::vector<uint8_t> glyph, partial;
    Clock::time_point last{}, sent{}, arrived{};
    unsigned updates = 0;
    Pointer(std::string local, std::string mac) {
        if (getrandom(&key, sizeof(key), 0) != sizeof(key))
            return;
        fd = socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        if (fd < 0 || inet_pton(AF_INET, local.c_str(), &a.sin_addr) != 1 ||
            bind(fd, (sockaddr *)&a, sizeof(a)) < 0) {
            disable();
            return;
        }
        a.sin_port = htons(47371);
        if (inet_pton(AF_INET, mac.c_str(), &a.sin_addr) != 1 ||
            connect(fd, (sockaddr *)&a, sizeof(a)) < 0)
            disable();
    }
    void disable() {
        if (fd >= 0)
            close(fd);
        fd = -1;
    }
    ~Pointer() { disable(); }
    bool healthy() const { return ready && shape && Clock::now() - last < 550ms; }
    void pump() {
        if (fd < 0)
            return;
        auto now = Clock::now();
        if (now - sent > 300ms) {
            uint8_t q[12];
            memcpy(q, "MON1", 4);
            memcpy(q + 4, &key, 8);
            send(fd, q, 12, 0);
            sent = now;
        }
        for (int n = 0; n < 128; ++n) {
            uint8_t buf[1200];
            ssize_t count = recv(fd, buf, sizeof(buf), 0);
            if (count < 0)
                break;
            if (count < 28 || memcmp(buf + 4, &key, 8))
                continue;
            uint32_t h32[4];
            memcpy(h32, buf + 12, sizeof(h32));
            for (auto &v : h32)
                v = ntohl(v);
            if (!memcmp(buf, "POS1", 4) && count == 28) {
                if (int32_t(h32[0] - sequence) <= 0 && now - last < 550ms)
                    continue;
                sequence = h32[0];
                last = now;
                ready = h32[3] == 1;
                int nx = h32[1] <= 65535 ? int(h32[1]) : -1, ny = h32[2] <= 65535 ? int(h32[2]) : -1;
                if (x != nx || y != ny) {
                    x = nx;
                    y = ny;
                    changed = true;
                    arrived = now;
                    updates++;
                }
            } else if (!memcmp(buf, "IMG1", 4) && h32[0] != shape && h32[0]) {
                int width = h32[2] >> 16, height = h32[2] & 65535;
                if (width < 1 || height < 1 || width > 96 || height > 96)
                    continue;
                size_t size = 4 * width * height, off = h32[1];
                if (off >= size || off % 1024 ||
                    size_t(count) - 28 != std::min<size_t>(1024, size - off))
                    continue;
                if (h32[0] != staging || size != partial.size()) {
                    parts.reset();
                    partial.resize(size);
                    staging = h32[0];
                }
                memcpy(partial.data() + off, buf + 28, count - 28);
                parts.set(off / 1024);
                if (parts.count() == (size + 1023) / 1024) {
                    w = width;
                    h = height;
                    hx = h32[3] >> 16;
                    hy = h32[3] & 65535;
                    glyph = partial;
                    shape = staging;
                    changed = newShape = true;
                }
            }
        }
    }
};
