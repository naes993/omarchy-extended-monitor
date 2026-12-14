// Local synthetic cursor packets only. Does not use or retain live cursor data.
#include "pointer.hpp"
#include <cassert>

int main() {
    int sender = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    assert(sender >= 0);
    sockaddr_in server{};
    server.sin_family = AF_INET;
    server.sin_port = htons(47371);
    server.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    assert(bind(sender, (sockaddr *)&server, sizeof(server)) == 0);
    Pointer receiver("127.0.0.1", "127.0.0.1");
    assert(!receiver.healthy());
    receiver.pump();
    sockaddr_in client{};
    socklen_t size = sizeof(client);
    uint8_t msg[12];
    assert(recvfrom(sender, msg, sizeof(msg), MSG_DONTWAIT, (sockaddr *)&client, &size) == 12);
    assert(!memcmp(msg, "MON1", 4));

    auto send = [&](const char *type, std::array<uint32_t, 4> fields, size_t bytes = 0, bool good = true) {
        uint8_t b[1052]{};
        memcpy(b, type, 4);
        memcpy(b + 4, msg + 4, 8);
        if (!good)
            b[4] ^= 0x80;
        for (auto &v : fields)
            v = htonl(v);
        memcpy(b + 12, fields.data(), 16);
        assert(bytes <= 1024);
        memset(b + 28, 7, bytes);
        assert(sendto(sender, b, 28 + bytes, 0, (sockaddr *)&client, size) == ssize_t(28 + bytes));
        receiver.pump();
    };

    send("POS1", {1, 11, 27, 1}, 0, false);
    assert(receiver.x == -1);
    send("POS1", {1, 11, 27, 1});
    assert(receiver.x == 11 && receiver.y == 27 && !receiver.healthy());
    send("POS1", {0, 49, 53, 1});
    assert(receiver.x == 11);
    send("IMG1", {2, 0, 97 << 16 | 1, 0}, 388);
    assert(receiver.shape == 0);
    const uint32_t dimensions = 32 << 16 | 16, hotspot = 4 << 16 | 7;
    send("IMG1", {3, 1024, dimensions, hotspot}, 1024);
    send("IMG1", {3, 1024, dimensions, hotspot}, 1024);
    send("IMG1", {3, 0, dimensions, hotspot}, 13);
    assert(!receiver.healthy());
    send("IMG1", {3, 0, dimensions, hotspot}, 1024);
    assert(receiver.healthy() && receiver.newShape);
    assert(receiver.hx == 4 && receiver.hy == 7 && receiver.w == 32 && receiver.h == 16);
    assert(receiver.glyph.size() == 2048 && receiver.glyph.back() == 7);
    send("POS1", {2, UINT32_MAX, UINT32_MAX, 1});
    assert(receiver.x == -1 && receiver.y == -1 && receiver.healthy());
    send("POS1", {3, 10, 20, 0});
    assert(!receiver.healthy());
    send("POS1", {4, 30, 40, 1});
    receiver.last -= 600ms;
    assert(!receiver.healthy());
    send("POS1", {1, 25, 45, 1});
    assert(receiver.healthy() && receiver.x == 25 && receiver.y == 45);
    close(sender);
    std::cout << "Cursor loopback passed\n";
}
