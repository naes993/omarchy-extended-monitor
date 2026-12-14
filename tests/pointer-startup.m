// Run on macOS. Exercise the real retry loop without changing Tailscale,
// touching the running app, or registering another login item.
#import <AppKit/AppKit.h>
#import <ServiceManagement/ServiceManagement.h>
#include <arpa/inet.h>
#include <assert.h>
#include <errno.h>
#include <sys/socket.h>

static int attempts;
static int failure;
static int simulatedBind(int fd, const struct sockaddr *sa, socklen_t count) {
    const struct sockaddr_in *local = (const struct sockaddr_in *)sa;
    assert(fd == 11 && count == sizeof(*local));
    assert(local->sin_family == AF_INET && local->sin_port == htons(47371));
    assert(local->sin_addr.s_addr == inet_addr("100.64.99.1"));
    ++attempts;
    if (attempts == 1) {
        errno = failure;
        return -1;
    }
    return 0;
}

#define bind simulatedBind
#define main monitorPointerEntry
#include "pointer.m"
#undef bind
#undef main

int main(void) {
    @autoreleasepool {
        struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(47371)};
        addr.sin_addr.s_addr = inet_addr("100.64.99.1");
        struct in_addr local, remote;
        assert(parsePeers(@"100.64.0.1\n100.127.255.254\n", &local, &remote));
        assert(!parsePeers(@"100.64.0.1\n100.64.0.1", &local, &remote));
        assert(!parsePeers(@"0.0.0.0\n100.64.0.1", &local, &remote));
        assert(!parsePeers(@"100.64.0.1\n100.128.0.1", &local, &remote));
        assert(!parsePeers(nil, &local, &remote));
        int recoverable[] = {EADDRNOTAVAIL, ENETDOWN, EINTR};
        for (int i = 0; i < 3; ++i) {
            failure = recoverable[i];
            attempts = 0;
            assert(bindPointer(11, &addr) == 0 && attempts == 2);
        }
        attempts = 0;
        failure = EADDRINUSE;
        assert(bindPointer(11, &addr) == -1 && attempts == 1 && errno == EADDRINUSE);
        puts("PASS delayed network, address retained, duplicate instance rejected.");
    }
    return 0;
}
