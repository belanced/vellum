#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <string>

#include "daemon/config/config.hpp"
#include "daemon/ipc/server.hpp"
#include "daemon/policy/policy.hpp"
#include "daemon/policy/power_monitor.hpp"
#include "daemon/pool/output_manager.hpp"

namespace {

volatile std::sig_atomic_t g_running = 1;

void handle_signal(int) {
    g_running = 0;
}

}  // namespace

int main(int argc, char** argv) {
    bool debug_mode = false;
    if (const char* env_dbg = std::getenv("VELLUM_DEBUG"); env_dbg && std::string(env_dbg) == "1") {
        debug_mode = true;
    }
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--debug" || arg == "-d") {
            debug_mode = true;
        }
    }

    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);

    vellum::Config config;
    std::string err;
    const auto cfg_path = vellum::default_config_path();
    if (auto loaded = vellum::load_config(cfg_path, err)) {
        config = std::move(*loaded);
    } else {
        std::cerr << "[vellumd] using default config (" << err << ")\n";
    }

    vellum::PolicyEngine policy;
    policy.set_fps_cap(config.fps_cap);

    vellum::OutputManager outputs;
    outputs.configure(config);

    vellum::PowerMonitor power;
    if (power.start([&](bool going_to_sleep) {
            if (going_to_sleep) {
                std::cout << "[vellumd] PrepareForSleep(true): pausing playback\n";
                outputs.set_global_paused(true);
                policy.set_paused(true);
            } else {
                std::cout << "[vellumd] PrepareForSleep(false): bumping generation and resuming\n";
                outputs.bump_all_generations();
                outputs.set_global_paused(false);
                policy.set_paused(false);
            }
        })) {
        std::cout << "[vellumd] subscribed to logind PrepareForSleep\n";
    }

    vellum::IpcServer server;
    const auto sock_path = vellum::default_socket_path();
    if (!server.listen(sock_path, err)) {
        std::cerr << "[vellumd] failed to listen on " << sock_path << ": " << err << "\n";
        return 1;
    }

    std::cout << "[vellumd] listening on " << sock_path << "\n";

    vellum::IpcCallbacks callbacks{
        .on_status = [&]() {
            return policy.snapshot_status(outputs.generation(),
                                          server.has_extension_client(),
                                          outputs.perf_snapshot());
        },
        .on_cli_cmd = [&](VellumCliCmd cmd) -> int32_t {
            switch (cmd) {
                case VELLUM_CLI_PAUSE:
                    policy.set_paused(true);
                    outputs.set_global_paused(true);
                    return 0;
                case VELLUM_CLI_RESUME:
                    policy.set_paused(false);
                    outputs.set_global_paused(false);
                    return 0;
                case VELLUM_CLI_RELOAD: {
                    std::string reload_err;
                    if (auto reloaded = vellum::load_config(cfg_path, reload_err)) {
                        config = std::move(*reloaded);
                        policy.set_fps_cap(config.fps_cap);
                        policy.set_transport_mode(VELLUM_TRANSPORT_SHM);
                        outputs.configure(config);
                        return 0;
                    }
                    return -ENOENT;
                }
            }
            return -EINVAL;
        },
        .on_set_policy = [&](const VellumSetPolicyPayload& p) {
            outputs.apply_policy(p);
            const std::string conn(p.connector);
            if (conn.empty() || conn == "*" || conn == "default") {
                policy.set_paused(p.paused != 0);
            }
            if (p.fps_cap > 0) policy.set_fps_cap(p.fps_cap);
        },
        .on_release_slot = [&](const VellumReleaseSlotPayload& p, int fence_fd) {
            outputs.release_slot(p, fence_fd);
        },
        .on_fallback_shm = [&](const VellumFallbackShmPayload& p) {
            if (p.generation == outputs.generation()) {
                policy.set_transport_mode(VELLUM_TRANSPORT_SHM);
            }
        },
        .on_extension_disconnected = [&]() {
            outputs.bump_all_generations();
        },
    };

    auto last_debug_log = std::chrono::steady_clock::now();
    if (debug_mode) {
        std::cout << "[vellumd] debug telemetry enabled (5s interval)\n";
    }

    while (g_running) {
        power.poll();
        const int wait_ms = outputs.pump_frames(server);
        server.poll_once(wait_ms, callbacks);

        if (debug_mode) {
            const auto now = std::chrono::steady_clock::now();
            if (now - last_debug_log >= std::chrono::seconds(5)) {
                last_debug_log = now;
                const auto st = callbacks.on_status();
                std::cout << std::fixed << std::setprecision(1)
                          << "[vellumd][debug] state=" << (st.paused ? "paused" : "running")
                          << " ext=" << (st.extension_connected ? "connected" : "disconnected")
                          << " fps=" << (st.actual_fps_x100 / 100.0) << "/" << (st.target_fps_x100 / 100.0)
                          << " decode_ms=" << (st.avg_decode_us / 1000.0)
                          << " (max=" << (st.max_decode_us / 1000.0) << ")"
                          << " cpu=" << (st.cpu_percent_x100 / 100.0) << "%"
                          << " rss=" << (st.rss_kb / 1024.0) << "MiB"
                          << " shm=" << (st.shm_pool_kb / 1024.0) << "MiB"
                          << " threads=" << st.thread_count
                          << " fds=" << st.open_fds
                          << " frames=" << st.frames_rendered
                          << " drops=" << st.dropped_frames << "\n";
            }
        }
    }

    power.stop();
    server.close();
    return 0;
}
