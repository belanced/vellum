#pragma once

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace vellum {

enum class SlotState {
    Free,
    Decoding,
    ReadyQueued,
    HeldByShell,
};

struct Slot {
    uint32_t id = 0;
    SlotState state = SlotState::Free;
    uint64_t pts_ns = 0;
    int release_fence_fd = -1;
    std::chrono::steady_clock::time_point held_since{};
};

class RingPool {
public:
    explicit RingPool(std::string connector, uint32_t slot_count = 4, uint32_t fence_timeout_ms = 500);
    ~RingPool();

    RingPool(const RingPool&) = delete;
    RingPool& operator=(const RingPool&) = delete;

    uint32_t generation() const { return generation_; }
    const std::string& connector() const { return connector_; }
    uint32_t slot_count() const { return static_cast<uint32_t>(slots_.size()); }
    uint64_t dropped_frames() const { return dropped_frames_; }
    uint64_t fence_timeouts() const { return fence_timeouts_; }

    uint32_t bump_generation();

    // Acquire a FREE slot (or recycle an unconsumed READY_QUEUED slot if none are FREE).
    // Returns std::nullopt when all slots are DECODING or HELD_BY_SHELL.
    std::optional<uint32_t> acquire_for_decode();
    void cancel_decode(uint32_t slot_id);

    bool mark_ready_queued(uint32_t slot_id, uint64_t pts_ns);
    std::optional<uint32_t> acquire_ready_for_shell();

    // Returns false if generation is stale or slot_id is invalid.
    bool release_from_shell(uint32_t slot_id, uint32_t generation, int release_fence_fd);

    // Poll pending release fences and reclaim timed-out fences.
    void poll_fences();

    SlotState slot_state(uint32_t slot_id) const;

private:
    void close_fence(Slot& slot);

    std::string connector_;
    uint32_t generation_ = 1;
    uint32_t fence_timeout_ms_ = 500;
    uint64_t dropped_frames_ = 0;
    uint64_t fence_timeouts_ = 0;
    std::vector<Slot> slots_;
};

}  // namespace vellum
