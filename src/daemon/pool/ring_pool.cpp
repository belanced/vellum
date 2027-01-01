#include "daemon/pool/ring_pool.hpp"

#include <poll.h>
#include <unistd.h>

#include <algorithm>
#include <utility>

namespace vellum {

RingPool::RingPool(std::string connector, uint32_t slot_count, uint32_t fence_timeout_ms)
    : connector_(std::move(connector)),
      fence_timeout_ms_(fence_timeout_ms),
      slots_(std::clamp(slot_count, 3U, 4U)) {
    for (uint32_t i = 0; i < slots_.size(); ++i) {
        slots_[i].id = i;
    }
}

RingPool::~RingPool() {
    for (auto& slot : slots_) {
        close_fence(slot);
    }
}

uint32_t RingPool::bump_generation() {
    ++generation_;
    for (auto& slot : slots_) {
        close_fence(slot);
        slot.state = SlotState::Free;
        slot.pts_ns = 0;
    }
    return generation_;
}

std::optional<uint32_t> RingPool::acquire_for_decode() {
    poll_fences();

    for (auto& slot : slots_) {
        if (slot.state == SlotState::Free) {
            slot.state = SlotState::Decoding;
            return slot.id;
        }
    }

    // Latest-frame-wins: recycle an unconsumed READY_QUEUED slot if no FREE slot exists.
    for (auto& slot : slots_) {
        if (slot.state == SlotState::ReadyQueued) {
            slot.state = SlotState::Decoding;
            ++dropped_frames_;
            return slot.id;
        }
    }

    ++dropped_frames_;
    return std::nullopt;
}

void RingPool::cancel_decode(uint32_t slot_id) {
    if (slot_id < slots_.size() && slots_[slot_id].state == SlotState::Decoding) {
        slots_[slot_id].state = SlotState::Free;
    }
}

bool RingPool::mark_ready_queued(uint32_t slot_id, uint64_t pts_ns) {
    if (slot_id >= slots_.size() || slots_[slot_id].state != SlotState::Decoding) {
        return false;
    }

    // Recycle any older unconsumed READY_QUEUED slot so the shell always sees the newest frame.
    for (auto& slot : slots_) {
        if (slot.id != slot_id && slot.state == SlotState::ReadyQueued) {
            slot.state = SlotState::Free;
            ++dropped_frames_;
        }
    }

    slots_[slot_id].pts_ns = pts_ns;
    slots_[slot_id].state = SlotState::ReadyQueued;
    return true;
}

std::optional<uint32_t> RingPool::acquire_ready_for_shell() {
    for (auto& slot : slots_) {
        if (slot.state == SlotState::ReadyQueued) {
            slot.state = SlotState::HeldByShell;
            slot.held_since = std::chrono::steady_clock::now();
            return slot.id;
        }
    }
    return std::nullopt;
}

bool RingPool::release_from_shell(uint32_t slot_id, uint32_t generation, int release_fence_fd) {
    if (generation != generation_ || slot_id >= slots_.size()) {
        if (release_fence_fd >= 0) {
            ::close(release_fence_fd);
        }
        return false;
    }

    auto& slot = slots_[slot_id];
    if (slot.state != SlotState::HeldByShell) {
        if (release_fence_fd >= 0) {
            ::close(release_fence_fd);
        }
        return false;
    }

    close_fence(slot);
    if (release_fence_fd < 0) {
        slot.state = SlotState::Free;
        return true;
    }

    slot.release_fence_fd = release_fence_fd;
    slot.held_since = std::chrono::steady_clock::now();
    poll_fences();
    return true;
}

void RingPool::poll_fences() {
    const auto now = std::chrono::steady_clock::now();
    for (auto& slot : slots_) {
        if (slot.state != SlotState::HeldByShell || slot.release_fence_fd < 0) {
            continue;
        }

        struct pollfd pfd {
            .fd = slot.release_fence_fd,
            .events = POLLIN,
            .revents = 0,
        };
        const int rc = ::poll(&pfd, 1, 0);
        if (rc > 0 && (pfd.revents & (POLLIN | POLLERR | POLLHUP))) {
            close_fence(slot);
            slot.state = SlotState::Free;
            continue;
        }

        const auto elapsed_ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(now - slot.held_since).count();
        if (elapsed_ms >= static_cast<int64_t>(fence_timeout_ms_)) {
            close_fence(slot);
            slot.state = SlotState::Free;
            ++fence_timeouts_;
        }
    }
}

SlotState RingPool::slot_state(uint32_t slot_id) const {
    return slots_.at(slot_id).state;
}

void RingPool::close_fence(Slot& slot) {
    if (slot.release_fence_fd >= 0) {
        ::close(slot.release_fence_fd);
        slot.release_fence_fd = -1;
    }
}

}  // namespace vellum
