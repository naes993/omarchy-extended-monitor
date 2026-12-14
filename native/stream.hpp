#pragma once
#include <rtc/rtc.hpp>
#include <sys/eventfd.h>
#include <unistd.h>
#include <cmath>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>
#include <mutex>
#include <thread>
#include <condition_variable>
#include <deque>
#include <string>
#include <stdexcept>
#include <vector>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_drm.h>
#include <libavutil/pixdesc.h>
}
using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
inline double millis(Clock::duration duration) {
    return std::chrono::duration<double, std::milli>(duration).count();
}
using Frame = std::shared_ptr<AVFrame>;
inline Frame newFrame() {
    return Frame(av_frame_alloc(), [](AVFrame *f) { av_frame_free(&f); });
}
struct Packet {
    rtc::binary bytes;
    Clock::time_point arrival;
};
struct Image {
    Frame frame;
    Clock::time_point arrival;
    uint64_t number = 0;
};
struct Decoder {
    int wake = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    AVCodecContext *ctx = nullptr;
    AVPacket *pkt = nullptr;
    std::mutex mu;
    std::condition_variable signal;
    std::deque<Packet> pending;
    Image latest;
    std::thread worker;
    bool done = false;
    std::atomic_bool bad = false;
    std::atomic_int errors = 0;
    std::atomic_uint64_t decoded = 0, bytes = 0, late = 0;
    std::atomic_bool requestIDR = false;

    explicit Decoder(bool hevc) {
        const AVCodec *codec = avcodec_find_decoder(hevc ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264);
        if (!codec)
            throw std::runtime_error("No FFmpeg decoder");
        ctx = avcodec_alloc_context3(codec);
        pkt = av_packet_alloc();
        if (!ctx || !pkt)
            throw std::runtime_error("Decoder allocation failed");
        ctx->thread_count = 1;
        ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;
        ctx->extra_hw_frames = 6;
        if (av_hwdevice_ctx_create(&ctx->hw_device_ctx, AV_HWDEVICE_TYPE_VAAPI, "/dev/dri/renderD128",
                                   nullptr, 0) < 0)
            throw std::runtime_error("VA-API device unavailable");
        ctx->get_format = [](AVCodecContext *, const AVPixelFormat *p) {
            for (; *p != AV_PIX_FMT_NONE; ++p)
                if (*p == AV_PIX_FMT_VAAPI)
                    return *p;
            return AV_PIX_FMT_NONE;
        };
        if (avcodec_open2(ctx, codec, nullptr) < 0)
            throw std::runtime_error("Failed to open VA-API decoder");
        worker = std::thread([this]() { run(); });
    }
    void enqueue(rtc::binary data) {
        if (data.empty() || data.size() > 16 * 1024 * 1024)
            return;
        std::lock_guard lock(mu);
        if (done)
            return;
        if (pending.size() >= 10) {
            pending.clear();
            requestIDR = true;
            ++late;
        }
        pending.push_back({std::move(data), Clock::now()});
        signal.notify_one();
    }
    void run() {
        for (;;) {
            Packet p;
            {
                std::unique_lock lock(mu);
                signal.wait(lock, [&] { return done || !pending.empty(); });
                if (done)
                    break;
                p = std::move(pending.front());
                pending.pop_front();
            }
            if (av_new_packet(pkt, (int)p.bytes.size()) < 0) {
                bad = true;
                return;
            }
            std::memcpy(pkt->data, p.bytes.data(), p.bytes.size());
            bytes += p.bytes.size();
            int status = avcodec_send_packet(ctx, pkt);
            av_packet_unref(pkt);
            if (status < 0) {
                ++errors;
                requestIDR = true;
                continue;
            }
            while (true) {
                Frame f = newFrame();
                status = avcodec_receive_frame(ctx, f.get());
                if (status == AVERROR(EAGAIN) || status == AVERROR_EOF)
                    break;
                if (status < 0 || f->format != AV_PIX_FMT_VAAPI) {
                    requestIDR = true;
                    ++errors;
                    break;
                }
                std::lock_guard lock(mu);
                latest = {std::move(f), p.arrival, ++decoded};
                uint64_t one = 1;
                auto ignored = write(wake, &one, sizeof(one));
                (void)ignored;
            }
        }
    }
    Image read() {
        std::lock_guard lock(mu);
        return latest;
    }
    ~Decoder() {
        {
            std::lock_guard lock(mu);
            done = true;
            signal.notify_all();
        }
        if (worker.joinable())
            worker.join();
        if (wake >= 0)
            close(wake);
        av_packet_free(&pkt);
        avcodec_free_context(&ctx);
    }
};

class Stream {
    std::shared_ptr<rtc::PeerConnection> pc;
    std::shared_ptr<rtc::Track> track;
    std::shared_ptr<rtc::DataChannel> channel;

  public:
    std::shared_ptr<Decoder> decoder;
    Stream(std::string localAddress, bool hevc) {
        decoder = std::make_shared<Decoder>(hevc);
        rtc::Configuration cfg;
        cfg.disableAutoNegotiation = true;
        cfg.bindAddress = localAddress;
        pc = std::make_shared<rtc::PeerConnection>(cfg);
        auto video = rtc::Description::Video("0", rtc::Description::Direction::RecvOnly);
        if (hevc)
            video.addH265Codec(100, "profile-id=1;tier-flag=0;level-id=153;tx-mode=SRST");
        else
            video.addH264Codec(100,
                               "level-asymmetry-allowed=1;packetization-mode=1;profile-level-id=640034");
        track = pc->addTrack(video);
        auto session = std::make_shared<rtc::RtcpReceivingSession>();
        if (hevc)
            track->setMediaHandler(std::make_shared<rtc::H265RtpDepacketizer>());
        else
            track->setMediaHandler(std::make_shared<rtc::H264RtpDepacketizer>());
        track->chainMediaHandler(session);
        track->onFrame([ref = std::weak_ptr<Decoder>(decoder)](rtc::binary data, rtc::FrameInfo) {
            if (auto d = ref.lock())
                d->enqueue(std::move(data));
        });
        channel = pc->createDataChannel("input");
        pc->setLocalDescription();
        for (int i = 0; i < 100 && pc->gatheringState() != rtc::PeerConnection::GatheringState::Complete;
             i++)
            std::this_thread::sleep_for(20ms);
        if (!pc->localDescription())
            throw std::runtime_error("WebRTC offer unavailable");
    }
    std::string offer() { return std::string(*pc->localDescription()); }
    void answer(std::string s) { pc->setRemoteDescription(rtc::Description(s, "answer")); }
    bool failed() {
        auto state = pc->state();
        return state == rtc::PeerConnection::State::Failed ||
               state == rtc::PeerConnection::State::Closed || decoder->bad;
    }
    void refresh() {
        if (track->isOpen())
            track->requestKeyframe();
    }
    ~Stream() { pc->close(); }
};
