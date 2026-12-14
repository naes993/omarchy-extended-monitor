#pragma once
#include <wayland-client.h>
#include "presentation.h"
#include <unordered_set>
// Wayland reports presentation in a common monotonic clock on Hyprland.
// This measures the receiver side only, never the full input-to-photon time.
struct Presentation {
    wp_presentation *feedback = nullptr;
    wl_surface *surface = nullptr;
    bool monotonic = false;
    struct Sample {
        Presentation *owner;
        struct wp_presentation_feedback *obj;
        long long frame, pointer;
    };
    std::unordered_set<Sample *> pending;
    uint64_t shown = 0, discarded = 0, zero = 0, frames = 0, movements = 0;
    double frame_ms = 0, pointer_ms = 0;
    static void registryGlobal(void *data, wl_registry *r, uint32_t id, const char *iface, uint32_t) {
        if (!strcmp(iface, wp_presentation_interface.name)) {
            auto &p = *static_cast<Presentation *>(data);
            p.feedback = (wp_presentation *)wl_registry_bind(r, id, &wp_presentation_interface, 1);
            static const wp_presentation_listener ls = {
                [](void *ctx, wp_presentation *, uint32_t clock) {
                    static_cast<Presentation *>(ctx)->monotonic = clock == CLOCK_MONOTONIC;
                }};
            wp_presentation_add_listener(p.feedback, &ls, data);
        }
    }
    void bind(wl_display *display, wl_surface *s) {
        surface = s;
        wl_registry *reg = wl_display_get_registry(display);
        static const wl_registry_listener callbacks = {registryGlobal,
                                                       [](void *, wl_registry *, uint32_t) {}};
        wl_registry_add_listener(reg, &callbacks, this);
        wl_display_roundtrip(display);
        wl_registry_destroy(reg);
    }
    static void release(Sample *s) {
        s->owner->pending.erase(s);
        wp_presentation_feedback_destroy(s->obj);
        delete s;
    }
    void watch(Clock::time_point frame, Clock::time_point cursor) {
        if (!feedback || pending.size() > 12)
            return;
        auto ns = [](auto t) {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(t.time_since_epoch()).count();
        };
        auto *s = new Sample{this, wp_presentation_feedback(feedback, surface), ns(frame), ns(cursor)};
        pending.insert(s);
        static const wp_presentation_feedback_listener listener = {
            [](void *, struct wp_presentation_feedback *, wl_output *) {},
            [](void *ctx, struct wp_presentation_feedback *, uint32_t hi, uint32_t lo, uint32_t nsec,
               uint32_t, uint32_t, uint32_t, uint32_t flags) {
                Sample *s = static_cast<Sample *>(ctx);
                auto &p = *s->owner;
                p.shown++;
                if (flags & WP_PRESENTATION_FEEDBACK_KIND_ZERO_COPY)
                    p.zero++;
                if (p.monotonic) {
                    auto time = ((int64_t(hi) << 32) + lo) * 1000000000LL + nsec;
                    if (s->frame > 0 && time >= s->frame) {
                        p.frame_ms += (time - s->frame) / 1e6;
                        p.frames++;
                    }
                    if (s->pointer > 0 && time >= s->pointer) {
                        p.pointer_ms += (time - s->pointer) / 1e6;
                        p.movements++;
                    }
                }
                release(s);
            },
            [](void *ctx, struct wp_presentation_feedback *) {
                auto s = static_cast<Sample *>(ctx);
                s->owner->discarded++;
                release(s);
            }};
        wp_presentation_feedback_add_listener(s->obj, &listener, s);
    }
    void reset() {
        while (!pending.empty())
            release(*pending.begin());
        if (feedback)
            wp_presentation_destroy(feedback);
        feedback = nullptr;
    }
};
