#pragma once

#include <chrono>
#include <cstdint>
#include <map>
#include <memory>
#include <string>

#include "daemon/codec/decoder.hpp"
#include "daemon/config/config.hpp"
#include "daemon/ipc/server.hpp"
#include "daemon/policy/policy.hpp"
#include "daemon/pool/buffer_pool.hpp"
#include "daemon/pool/ring_pool.hpp"

namespace vellum {

struct OutputStream {
    std::string connector;
    std::string media_path;
    Decoder decoder;
    RingPool ring_pool;
    ShmPool shm_pool;
    bool paused = false;
    uint32_t fps_cap = 60;
    bool pool_announced = false;
    uint64_t last_sent_pts_ns = 0;
    std::chrono::steady_clock::time_point next_frame_at = std::chrono::steady_clock::now();

    OutputStream(std::string conn, std::string media, uint32_t fence_timeout_ms)
        : connector(std::move(conn)),
          media_path(std::move(media)),
          ring_pool(connector, 4, fence_timeout_ms) {}
};

class OutputManager {
public:
    void configure(const Config& cfg);
    void bump_all_generations();
    void reset_announcements();

    void set_global_paused(bool paused);
    bool is_global_paused() const { return global_paused_; }
    bool is_stream_paused(const std::string& connector) const;

    void apply_policy(const VellumSetPolicyPayload& p);
    bool release_slot(const VellumReleaseSlotPayload& p, int release_fence_fd);

    // Returns recommended poll timeout in milliseconds until next frame deadline.
    int pump_frames(IpcServer& server);
    void poll_all_fences();

    uint32_t generation() const { return generation_; }
    size_t stream_count() const { return streams_.size(); }
    bool is_panoramic() const { return panoramic_; }
    uint64_t total_dropped_frames() const;
    std::string primary_backend() const;
    PerfSnapshot perf_snapshot() const;

private:
    bool open_stream(OutputStream& stream, const Config& cfg);

    Config last_config_;
    bool panoramic_ = false;
    bool global_paused_ = false;
    uint32_t generation_ = 1;
    uint64_t total_frames_rendered_ = 0;
    uint64_t window_frames_ = 0;
    std::chrono::steady_clock::time_point fps_window_start_ = std::chrono::steady_clock::now();
    uint32_t measured_fps_x100_ = 0;
    double avg_decode_us_ = 0.0;
    uint32_t max_decode_us_ = 0;
    std::map<std::string, std::unique_ptr<OutputStream>> streams_;
};

}  // namespace vellum
