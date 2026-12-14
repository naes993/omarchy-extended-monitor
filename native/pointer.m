// Position and current cursor glyph for the TailRemote virtual display only.
// No keyboard hooks, event taps, screen recording, or input injection.
#import <AppKit/AppKit.h>
#import <CoreGraphics/CoreGraphics.h>
#import <ServiceManagement/ServiceManagement.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/socket.h>
#include <time.h>
#include <poll.h>

static double now(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9; }

// Only change the user's login preference on an explicit management command.
// Launching the app normally respects any changes made in System Settings.
static int loginCommand(const char *command) {
    SMAppService *item = SMAppService.mainAppService;
    NSError *error = nil;
    if (!strcmp(command, "--enable-login")) {
        if (item.status == SMAppServiceStatusNotRegistered ||
            item.status == SMAppServiceStatusNotFound)
            [item registerAndReturnError:&error];
    } else if (!strcmp(command, "--disable-login")) {
        if (item.status == SMAppServiceStatusEnabled ||
            item.status == SMAppServiceStatusRequiresApproval)
            [item unregisterAndReturnError:&error];
    } else if (strcmp(command, "--login-status")) {
        return 2;
    }
    if (error) {
        fprintf(stderr, "Login item: %s\n", error.localizedDescription.UTF8String);
        return 1;
    }
    SMAppServiceStatus status = item.status;
    switch (status) {
    case SMAppServiceStatusEnabled: puts("enabled"); break;
    case SMAppServiceStatusNotRegistered: puts("disabled"); break;
    case SMAppServiceStatusRequiresApproval: puts("requires approval"); break;
    case SMAppServiceStatusNotFound: puts("not found"); break;
    default: return 1;
    }
    if (!strcmp(command, "--enable-login"))
        return status == SMAppServiceStatusEnabled ? 0 : 1;
    if (!strcmp(command, "--disable-login"))
        return status == SMAppServiceStatusNotRegistered ? 0 : 1;
    return 0;
}

// At login the Tailscale address may not exist yet. Wait for that exact
// address, keeping the run loop responsive and never binding to all interfaces.
static int bindPointer(int fd, const struct sockaddr_in *addr) {
    double delay = 0.5;
    for (;;) {
        if (bind(fd, (const struct sockaddr *)addr, sizeof(*addr)) == 0)
            return 0;
        if (errno == EINTR)
            continue;
        if (errno != EADDRNOTAVAIL && errno != ENETDOWN)
            return -1;
        @autoreleasepool {
            [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:delay]];
        }
        delay = MIN(5.0, delay * 2.0);
    }
}

static CGRect monitor(void) {
    for (NSScreen *s in NSScreen.screens) {
        if ([s.localizedName isEqualToString:@"TailRemote Display"]) {
            CGDirectDisplayID did = [s.deviceDescription[@"NSScreenNumber"] unsignedIntValue];
            if (CGDisplayIsActive(did) && !CGDisplayIsInMirrorSet(did))
                return CGDisplayBounds(did);
        }
    }
    return CGRectNull;
}
static NSData *raster(NSCursor *cursor, int *w, int *h, int *x, int *y) {
    NSImage *image = cursor.image;
    if (!image || image.size.width <= 0 || image.size.height <= 0)
        return nil;
    CGFloat scale = MIN(2.0, 96.0 / MAX(image.size.width, image.size.height));
    *w = MAX(1, lround(image.size.width * scale));
    *h = MAX(1, lround(image.size.height * scale));
    *x = lround(cursor.hotSpot.x * scale);
    *y = lround(cursor.hotSpot.y * scale);
    NSMutableData *bytes = [NSMutableData dataWithLength:(*w) * (*h) * 4];
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef c = CGBitmapContextCreate(bytes.mutableBytes, *w, *h, 8, *w * 4, cs,
                                           kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
    CGColorSpaceRelease(cs);
    if (!c)
        return nil;
    [NSGraphicsContext saveGraphicsState];
    [NSGraphicsContext setCurrentContext:[NSGraphicsContext graphicsContextWithCGContext:c flipped:NO]];
    [image drawInRect:NSMakeRect(0, 0, *w, *h)
             fromRect:NSZeroRect
            operation:NSCompositingOperationCopy
             fraction:1];
    [NSGraphicsContext restoreGraphicsState];
    CGContextRelease(c);
    return bytes;
}
static BOOL tailAddress(NSString *value, struct in_addr *out) {
    const char *ip = value.UTF8String;
    return ip && strlen(ip) == [value lengthOfBytesUsingEncoding:NSUTF8StringEncoding] &&
           inet_pton(AF_INET, ip, out) == 1 && (ntohl(out->s_addr) & 0xffc00000u) == 0x64400000u;
}

static BOOL parsePeers(NSString *config, struct in_addr *local, struct in_addr *remote) {
    NSString *text = [config stringByTrimmingCharactersInSet:NSCharacterSet.whitespaceAndNewlineCharacterSet];
    NSArray<NSString *> *lines = [text componentsSeparatedByString:@"\n"];
    return lines.count == 2 && tailAddress(lines[0], local) && tailAddress(lines[1], remote) &&
           local->s_addr != remote->s_addr;
}

int main(int argc, char **argv) {
    @autoreleasepool {
        if (argc == 2 && (!strcmp(argv[1], "--enable-login") || !strcmp(argv[1], "--disable-login") ||
                          !strcmp(argv[1], "--login-status")))
            return loginCommand(argv[1]);
        struct sockaddr_in addr = {.sin_family = AF_INET, .sin_port = htons(47371)}, peer = {0};
        struct in_addr allowed;
        NSString *path = [@"~/.config/extended-monitor/peers" stringByExpandingTildeInPath];
        NSString *config = [NSString stringWithContentsOfFile:path encoding:NSUTF8StringEncoding error:NULL];
        if (!parsePeers(config, &addr.sin_addr, &allowed)) {
            fprintf(stderr, "Set two distinct Tailscale IPv4 addresses in %s, Mac first, one per line.\n",
                    path.fileSystemRepresentation);
            return 1;
        }
        if (argc == 2 && !strcmp(argv[1], "--check-config"))
            return 0;
        [NSApplication sharedApplication];
        [NSApp setActivationPolicy:NSApplicationActivationPolicyProhibited];
        int fd = socket(AF_INET, SOCK_DGRAM, 0);
        if (fd < 0 || bindPointer(fd, &addr) != 0) {
            perror("cursor bind");
            return 1;
        }
        if (fcntl(fd, F_SETFL, O_NONBLOCK) < 0) {
            perror("cursor nonblocking");
            return 1;
        }
        double activeUntil = 0, geometryAt = 0, shapeAt = 0, resendAt = 0, heartbeat = 0;
        CGRect bounds = CGRectNull;
        uint32_t sequence = 0, shape = 0;
        uint64_t token = 0;
        int px = -1, py = -1, w = 0, h = 0, hx = 0, hy = 0;
        NSData *glyph = nil;
        for (;;)
            @autoreleasepool {
                double t = now();
                if (t >= activeUntil) {
                    struct pollfd fds = {.fd = fd, .events = POLLIN};
                    poll(&fds, 1, 500);
                    [[NSRunLoop currentRunLoop] runUntilDate:[NSDate dateWithTimeIntervalSinceNow:.001]];
                    t = now();
                }
                for (int i = 0; i < 16; i++) {
                    struct sockaddr_in from = {0};
                    socklen_t alen = sizeof(from);
                    uint8_t buf[64];
                    ssize_t n = recvfrom(fd, buf, sizeof(buf), 0, (struct sockaddr *)&from, &alen);
                    if (n < 0)
                        break;
                    if (n != 12 || memcmp(buf, "MON1", 4) || from.sin_addr.s_addr != allowed.s_addr)
                        continue;
                    uint64_t next;
                    memcpy(&next, buf + 4, 8);
                    if (next != token || t >= activeUntil) {
                        token = next;
                        geometryAt = heartbeat = resendAt = shapeAt = 0;
                        glyph = nil;
                    }
                    peer = from;
                    activeUntil = t + 1.1;
                }
                if (t >= activeUntil)
                    continue;
                if (t >= geometryAt) {
                    bounds = monitor();
                    geometryAt = t + .25;
                }
                int x = -1, y = -1;
                if (!CGRectIsNull(bounds) && !CGRectIsEmpty(bounds)) {
                    CGEventRef e = CGEventCreate(NULL);
                    if (e) {
                        CGPoint p = CGEventGetLocation(e);
                        CFRelease(e);
                        if (CGRectContainsPoint(bounds, p) && CGCursorIsVisible()) {
                            x = (int)((p.x - bounds.origin.x) * 65535.0 / bounds.size.width);
                            y = (int)((p.y - bounds.origin.y) * 65535.0 / bounds.size.height);
                        }
                    }
                }
                if ((x >= 0 || !glyph) && t >= shapeAt) {
                    NSCursor *cursor = x < 0 ? NSCursor.arrowCursor : NSCursor.currentSystemCursor;
                    if (!cursor || !cursor.image)
                        cursor = NSCursor.arrowCursor;
                    int nw = 0, nh = 0, nx = 0, ny = 0;
                    NSData *data = raster(cursor, &nw, &nh, &nx, &ny);
                    if (data && (nw != w || nh != h || nx != hx || ny != hy || ![glyph isEqual:data])) {
                        w = nw;
                        h = nh;
                        hx = nx;
                        hy = ny;
                        glyph = data;
                        ++shape;
                        resendAt = 0;
                    }
                    shapeAt = t + 1.0 / 24;
                }
                if (t >= resendAt && glyph) {
                    for (uint32_t off = 0; off < glyph.length; off += 1024) {
                        uint8_t b[1056] = {0};
                        memcpy(b, "IMG1", 4);
                        memcpy(b + 4, &token, 8);
                        uint32_t hdr[] = {htonl(shape), htonl(off), htonl((w << 16) | h),
                                          htonl((hx << 16) | hy)};
                        memcpy(b + 12, hdr, sizeof(hdr));
                        size_t count = MIN(1024, glyph.length - off);
                        memcpy(b + 28, (const uint8_t *)glyph.bytes + off, count);
                        sendto(fd, b, 28 + count, 0, (struct sockaddr *)&peer, sizeof(peer));
                    }
                    resendAt = t + 1;
                }
                if (x != px || y != py || t >= heartbeat) {
                    uint8_t b[28];
                    memcpy(b, "POS1", 4);
                    memcpy(b + 4, &token, 8);
                    uint32_t hdr[] = {htonl(++sequence), htonl(x), htonl(y),
                                      htonl(!CGRectIsNull(bounds))};
                    memcpy(b + 12, hdr, sizeof(hdr));
                    sendto(fd, b, sizeof(b), 0, (struct sockaddr *)&peer, sizeof(peer));
                    heartbeat = t + .075;
                    px = x;
                    py = y;
                }
                [[NSRunLoop currentRunLoop]
                    runUntilDate:[NSDate dateWithTimeIntervalSinceNow:MAX(.0005, .0075 - (now() - t))]];
            }
    }
}
