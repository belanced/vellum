#pragma once

#include <chrono>
#include <cstdint>
#include <string>

#include "vellum/protocol.h"

namespace vellum {

struct PerfSnapshot {
    uint64_t frames_rendered = 0;
    uint64_t dropped_frames = 0;
    uint64_t shm_pool_kb = 0;
    uint32_t actual_fps_x100 = 0;
    uint32_t target_fps_x100 = 0;
    uint32_t avg_decode_us = 0;
    uint32_t max_decode_us = 0;
    uint32_t active_streams = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    std::string decoder_backend = "uninitialized";
};

class PolicyEngine {
public:
    PolicyEngine();

    void set_paused(bool paused) { paused_ = paused; }
    bool is_paused() const { return paused_; }

    void set_transport_mode(VellumTransportMode mode) { transport_mode_ = mode; }
    VellumTransportMode transport_mode() const { return transport_mode_; }

    void set_fps_cap(uint32_t fps_cap) { fps_cap_ = fps_cap; }
    uint32_t fps_cap() const { return fps_cap_; }

    VellumStatusPayload snapshot_status(uint32_t generation,
                                        bool extension_connected,
                                        const PerfSnapshot& perf) const;

private:
    bool paused_ = false;
    uint32_t fps_cap_ = 60;
    VellumTransportMode transport_mode_ = VELLUM_TRANSPORT_SHM;
    std::chrono::steady_clock::time_point start_time_;
    mutable uint64_t last_proc_ticks_ = 0;
    mutable std::chrono::steady_clock::time_point last_cpu_sample_{};
    mutable uint32_t last_cpu_percent_x100_ = 0;
};

}  // namespace vellum
