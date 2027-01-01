#include "daemon/policy/policy.hpp"

#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

namespace vellum {

namespace {

struct ProcStatusInfo {
    uint64_t rss_kb = 0;
    uint32_t threads = 0;
};

ProcStatusInfo read_proc_status() {
    ProcStatusInfo info{};
    std::ifstream in("/proc/self/status");
    std::string line;
    while (std::getline(in, line)) {
        if (line.rfind("VmRSS:", 0) == 0) {
            try {
                info.rss_kb = std::stoull(line.substr(6));
            } catch (...) {
            }
        } else if (line.rfind("Threads:", 0) == 0) {
            try {
                info.threads = static_cast<uint32_t>(std::stoul(line.substr(8)));
            } catch (...) {
            }
        }
    }
    return info;
}

uint64_t read_proc_cpu_ticks() {
    std::ifstream in("/proc/self/stat");
    std::string content;
    if (!std::getline(in, content)) return 0;
    const auto rparen = content.rfind(')');
    if (rparen == std::string::npos || rparen + 2 >= content.size()) return 0;
    std::istringstream iss(content.substr(rparen + 2));
    // Field 3 is state, ..., field 14 is utime, field 15 is stime.
    std::string tok;
    uint64_t utime = 0;
    uint64_t stime = 0;
    for (int field = 3; field <= 15; ++field) {
        if (!(iss >> tok)) return 0;
        if (field == 14) utime = std::stoull(tok);
        if (field == 15) stime = std::stoull(tok);
    }
    return utime + stime;
}

uint32_t count_open_fds() {
    uint32_t count = 0;
    std::error_code ec;
    for (const auto& entry : std::filesystem::directory_iterator("/proc/self/fd", ec)) {
        (void)entry;
        ++count;
    }
    return count;
}

}  // namespace

PolicyEngine::PolicyEngine()
    : start_time_(std::chrono::steady_clock::now()),
      last_proc_ticks_(read_proc_cpu_ticks()),
      last_cpu_sample_(start_time_) {}

VellumStatusPayload PolicyEngine::snapshot_status(uint32_t generation,
                                                  bool extension_connected,
                                                  const PerfSnapshot& perf) const {
    const auto now = std::chrono::steady_clock::now();
    const uint64_t ticks = read_proc_cpu_ticks();
    const double dt = std::chrono::duration<double>(now - last_cpu_sample_).count();
    if (dt >= 0.2) {
        const long clk_tck = ::sysconf(_SC_CLK_TCK);
        if (clk_tck > 0 && ticks >= last_proc_ticks_) {
            const double cpu_sec = static_cast<double>(ticks - last_proc_ticks_) / static_cast<double>(clk_tck);
            const double pct = (cpu_sec / dt) * 100.0;
            last_cpu_percent_x100_ = static_cast<uint32_t>(std::clamp(pct * 100.0, 0.0, 1000000.0));
        }
        last_proc_ticks_ = ticks;
        last_cpu_sample_ = now;
    }

    const auto proc = read_proc_status();

    VellumStatusPayload st{};
    st.paused = paused_ ? 1U : 0U;
    st.transport_mode = static_cast<uint32_t>(transport_mode_);
    st.generation = generation;
    st.open_fds = count_open_fds();
    st.dropped_frames = perf.dropped_frames;
    st.rss_kb = proc.rss_kb;
    std::strncpy(st.decoder_backend, perf.decoder_backend.c_str(), sizeof(st.decoder_backend) - 1);
    st.frames_rendered = perf.frames_rendered;
    st.uptime_sec = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(now - start_time_).count());
    st.shm_pool_kb = perf.shm_pool_kb;
    st.actual_fps_x100 = perf.actual_fps_x100;
    st.target_fps_x100 = perf.target_fps_x100;
    st.avg_decode_us = perf.avg_decode_us;
    st.max_decode_us = perf.max_decode_us;
    st.cpu_percent_x100 = last_cpu_percent_x100_;
    st.thread_count = proc.threads;
    st.active_streams = perf.active_streams;
    st.extension_connected = extension_connected ? 1U : 0U;
    st.width = perf.width;
    st.height = perf.height;
    return st;
}

}  // namespace vellum
