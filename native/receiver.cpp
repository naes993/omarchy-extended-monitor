#include "surface.hpp"
#include <csignal>
#include <cmath>
#include <iomanip>
#include <sys/eventfd.h>

static volatile sig_atomic_t finished = 0, cycle = 0, toggle = 0;
static void onSignal(int sig) {
    if (sig == SIGUSR1)
        cycle = 1;
    else if (sig == SIGUSR2)
        toggle = 1;
    else
        finished = 1;
}
static std::string exchange(const std::string &header, const std::string &data = {}) {
    std::cout << header << ' ' << data.size() << '\n' << data << std::flush;
    int n = 0;
    if (!(std::cin >> n) || n < 0 || n > 131072)
        throw std::runtime_error("Signaling unavailable");
    std::cin.get();
    std::string reply(n, '\0');
    if (!std::cin.read(reply.data(), n))
        throw std::runtime_error("No signaling answer");
    return reply;
}
int main(int argc, char **argv) try {
    if (argc != 4)
        return 2;
    // Stdout is reserved for the binary offer/answer channel to the launcher.
    rtc::InitLogger(rtc::LogLevel::Error, [](rtc::LogLevel, const std::string &message) {
        std::cerr << "WebRTC: " << message << "\n";
    });
    std::cerr << std::fixed << std::setprecision(2);
    Pointer ptr(argv[1], argv[2]);
    int profile = std::clamp(atoi(argv[3]), 1, 3);
    bool independent = true;
    bool usePointer = false;
    std::unique_ptr<Surface> screen;
    std::unique_ptr<Stream> stream;
    signal(SIGINT, onSignal);
    signal(SIGTERM, onSignal);
    signal(SIGUSR1, onSignal);
    signal(SIGUSR2, onSignal);
    auto start = Clock::now(), report = start, refresh = start, lastImage = start;
    bool ready = false, firstReport = true;
    uint64_t seq = 0, presented = 0, skipped = 0;
    int active = 0, retries = 0;
    auto begin = [&] {
        auto next = std::make_unique<Stream>(argv[1], profile == 3);
        auto until = Clock::now() + 350ms;
        do {
            ptr.pump();
            if (ptr.healthy())
                break;
            pollfd f = {ptr.fd, POLLIN, 0};
            poll(&f, 1, 10);
        } while (Clock::now() < until);
        usePointer = independent && ptr.healthy();
        auto answer = exchange("offer " + std::to_string(profile) + " " + std::to_string(!usePointer),
                               next->offer());
        next->answer(answer);
        stream = std::move(next);
        active = profile;
        seq = presented = skipped = 0;
        lastImage = refresh = start = report = Clock::now();
        firstReport = true;
        std::cerr << "Receiver profile " << profile
                  << " cursor=" << (usePointer ? "separate" : "embedded") << "\n";
    };
    begin();
    while (!finished) {
        bool repaint = false;
        if (screen) {
            SDL_Event e;
            while (SDL_PollEvent(&e)) {
                if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
                    finished = 1;
                if (e.type == SDL_EVENT_WINDOW_EXPOSED || e.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED)
                    repaint = true;
                if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat &&
                    !(e.key.mod & (SDL_KMOD_CTRL | SDL_KMOD_ALT | SDL_KMOD_GUI))) {
                    switch (e.key.key) {
                    case SDLK_ESCAPE:
                        finished = 1;
                        break;
                    case SDLK_1:
                    case SDLK_2:
                    case SDLK_3:
                        profile = e.key.key - SDLK_0;
                        break;
                    case SDLK_C:
                        toggle = 1;
                        break;
                    case SDLK_S:
                        screen->sharpness = screen->sharpness > 0 ? 0 : .22f;
                        repaint = true;
                        std::cerr << "Sharpen " << screen->sharpness << "\n";
                        break;
                    }
                }
            }
        }
        if (finished)
            break;
        if (cycle) {
            profile = 1 + profile % 3;
            cycle = 0;
        }
        if (toggle) {
            independent = !independent;
            toggle = 0;
        }
        if (profile != active) {
            retries = 0;
            begin();
        }
        ptr.pump();
        auto now = Clock::now();
        bool desired = independent && ptr.healthy();
        if (desired != usePointer) {
            auto ok = exchange("cursor " + std::to_string(!desired));
            if (ok != "OK")
                throw std::runtime_error("Cursor fallback failed");
            usePointer = desired;
            repaint = true;
            std::cerr << "Cursor " << (desired ? "separate" : "embedded") << "\n";
        }
        if (stream->failed() || now - lastImage > (seq ? 45s : 12s)) {
            if (++retries > 2)
                throw std::runtime_error("Video stream lost");
            std::cerr << "Reconnecting video\n";
            begin();
            continue;
        }
        auto &decoder = *stream->decoder;
        // A motionless desktop is normal. Avoid forcing high bitrate IDRs on
        // every short pause while still recovering missing initial pictures.
        if (((decoder.requestIDR || !seq) && now - refresh > 1200ms) ||
            (now - lastImage > 12s && now - refresh > 10s)) {
            refresh = now;
            decoder.requestIDR = false;
            stream->refresh();
        }
        auto img = decoder.read();
        Clock::time_point arrival{};
        if (img.frame && seq != img.number) {
            if (!screen)
                screen = std::make_unique<Surface>();
            screen->upload(img.frame);
            if (!seq)
                std::cerr << "VA-API DMA-BUF " << img.frame->width << "x" << img.frame->height << "\n";
            skipped += img.number - seq - 1;
            seq = img.number;
            presented++;
            arrival = img.arrival;
            lastImage = now;
            repaint = true;
            retries = 0;
        }
        if (screen && (repaint || (usePointer && ptr.changed))) {
            // A VA-API fence can complete while the pointer is moving.
            // Sample the latest position immediately before presenting.
            ptr.pump();
            if (screen->draw(ptr, usePointer, arrival) && !ready) {
                if (exchange("ready") != "OK")
                    throw std::runtime_error("No ready acknowledgement");
                ready = true;
            }
        }
        if (screen && now - report > (firstReport ? 5s : 60s)) {
            auto &p = screen->timing;
            std::cerr << "rendered=" << presented << " decoded=" << decoder.decoded
                      << " skipped=" << skipped << " errors=" << decoder.errors << " shown=" << p.shown
                      << " zero_copy=" << p.zero << " discarded=" << p.discarded
                      << " receive_present_ms=" << p.frame_ms / std::max<uint64_t>(1, p.frames)
                      << " pointer_updates=" << ptr.updates << " pointer_shown=" << p.movements
                      << " pointer_ms=" << p.pointer_ms / std::max<uint64_t>(1, p.movements)
                      << " bytes=" << decoder.bytes << "\n";
            report = now;
            firstReport = false;
        }
        pollfd f[2] = {{ptr.fd, POLLIN, 0}, {decoder.wake, POLLIN, 0}};
        poll(f, 2, 8);
        uint64_t tmp;
        auto ignored = read(decoder.wake, &tmp, sizeof(tmp));
        (void)ignored;
    }
    return 0;
} catch (const std::exception &e) {
    std::cerr << "Native viewer: " << e.what() << "\n";
    return 1;
}
