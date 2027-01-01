#include <cstdlib>
#include <iostream>

#include "daemon/pool/ring_pool.hpp"

#define CHECK(cond)                                                                           \
    do {                                                                                      \
        if (!(cond)) {                                                                        \
            std::cerr << "CHECK failed at line " << __LINE__ << ": " << #cond << "\n";        \
            std::exit(1);                                                                     \
        }                                                                                     \
    } while (0)

int main() {
    vellum::RingPool pool("DP-1", 3, 500);
    CHECK(pool.slot_count() == 3);
    CHECK(pool.generation() == 1);

    // Acquire -> ReadyQueued -> HeldByShell -> Release(immediate) -> Free
    auto s0 = pool.acquire_for_decode();
    CHECK(s0.has_value());
    CHECK(pool.slot_state(*s0) == vellum::SlotState::Decoding);

    CHECK(pool.mark_ready_queued(*s0, 1000));
    CHECK(pool.slot_state(*s0) == vellum::SlotState::ReadyQueued);

    auto ready = pool.acquire_ready_for_shell();
    CHECK(ready.has_value() && *ready == *s0);
    CHECK(pool.slot_state(*s0) == vellum::SlotState::HeldByShell);

    // Stale generation release must be ignored.
    CHECK(!pool.release_from_shell(*s0, 999, -1));
    CHECK(pool.slot_state(*s0) == vellum::SlotState::HeldByShell);

    // Valid release returns slot to Free.
    CHECK(pool.release_from_shell(*s0, 1, -1));
    CHECK(pool.slot_state(*s0) == vellum::SlotState::Free);

    // Backpressure: hold all 3 slots -> next acquire returns nullopt & increments drops.
    for (int i = 0; i < 3; ++i) {
        auto s = pool.acquire_for_decode();
        CHECK(s.has_value());
        CHECK(pool.mark_ready_queued(*s, static_cast<uint64_t>(2000 + i)));
        auto h = pool.acquire_ready_for_shell();
        CHECK(h.has_value());
    }
    CHECK(!pool.acquire_for_decode().has_value());
    CHECK(pool.dropped_frames() == 1);

    // Generation bump resets all slots to Free.
    CHECK(pool.bump_generation() == 2);
    for (uint32_t i = 0; i < 3; ++i) {
        CHECK(pool.slot_state(i) == vellum::SlotState::Free);
    }

    std::cout << "test_ring_pool: all assertions passed\n";
    return 0;
}
