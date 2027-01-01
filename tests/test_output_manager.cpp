#include <cstdlib>
#include <cstring>
#include <iostream>

#include "daemon/policy/power_monitor.hpp"
#include "daemon/pool/output_manager.hpp"

#define CHECK(cond)                                                                        \
    do {                                                                                   \
        if (!(cond)) {                                                                     \
            std::cerr << "CHECK failed at line " << __LINE__ << ": " << #cond << "\n";     \
            std::exit(1);                                                                  \
        }                                                                                  \
    } while (0)

int main() {
    // 1. Per-output mode with two monitors (DP-1, DP-2)
    vellum::Config cfg;
    cfg.scaling = VELLUM_SCALE_COVER;
    cfg.output_media["DP-1"] = "";
    cfg.output_media["DP-2"] = "";

    vellum::OutputManager mgr;
    mgr.configure(cfg);
    CHECK(!mgr.is_panoramic());
    CHECK(mgr.stream_count() == 2);
    const uint32_t gen1 = mgr.generation();

    // Per-output fullscreen pause affects only DP-1, leaving DP-2 running.
    VellumSetPolicyPayload p{};
    std::strncpy(p.connector, "DP-1", sizeof(p.connector) - 1);
    p.paused = 1;
    mgr.apply_policy(p);
    CHECK(mgr.is_stream_paused("DP-1"));
    CHECK(!mgr.is_stream_paused("DP-2"));

    // Global pause ("*") pauses all outputs; global resume restores DP-2 while DP-1 stays paused.
    VellumSetPolicyPayload gp{};
    std::strncpy(gp.connector, "*", sizeof(gp.connector) - 1);
    gp.paused = 1;
    mgr.apply_policy(gp);
    CHECK(mgr.is_global_paused());
    CHECK(mgr.is_stream_paused("DP-1"));
    CHECK(mgr.is_stream_paused("DP-2"));

    gp.paused = 0;
    mgr.apply_policy(gp);
    CHECK(!mgr.is_global_paused());
    CHECK(mgr.is_stream_paused("DP-1"));
    CHECK(!mgr.is_stream_paused("DP-2"));

    // Suspend/resume bumps generation across all streams.
    mgr.bump_all_generations();
    CHECK(mgr.generation() == gen1 + 1);

    // 2. Panoramic span mode consolidates into a single shared "panoramic" stream.
    cfg.scaling = VELLUM_SCALE_PANORAMIC;
    cfg.panoramic_media = "/tmp/nonexistent-placeholder.mp4";
    mgr.configure(cfg);
    CHECK(mgr.is_panoramic());
    CHECK(mgr.stream_count() == 1);
    CHECK(mgr.generation() == gen1 + 2);

    // 3. PowerMonitor initializes cleanly on systemd hosts.
    vellum::PowerMonitor pm;
    (void)pm.start([](bool) {});
    pm.poll();
    pm.stop();

    std::cout << "test_output_manager: all assertions passed\n";
    return 0;
}
