#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "vellum/protocol.h"

namespace {

volatile std::sig_atomic_t g_keep_running = 1;

void handle_sigint(int) {
    g_keep_running = 0;
}

std::filesystem::path socket_path() {
    if (const char* runtime_dir = std::getenv("XDG_RUNTIME_DIR"); runtime_dir && *runtime_dir) {
        return std::filesystem::path(runtime_dir) / "vellum.sock";
    }
    return std::filesystem::path("/tmp/vellum.sock");
}

bool send_msg(int fd, VellumMsgType type, uint32_t seq, const void* payload, uint32_t len) {
    VellumMsgHeader hdr{
        .magic = VELLUM_PROTOCOL_MAGIC,
        .version = VELLUM_PROTOCOL_VERSION,
        .type = static_cast<uint16_t>(type),
        .seq = seq,
        .payload_len = len,
    };
    iovec iov[2]{};
    iov[0].iov_base = &hdr;
    iov[0].iov_len = sizeof(hdr);
    size_t count = 1;
    if (payload && len > 0) {
        iov[1].iov_base = const_cast<void*>(payload);
        iov[1].iov_len = len;
        count = 2;
    }
    msghdr msg{};
    msg.msg_iov = iov;
    msg.msg_iovlen = count;
    return ::sendmsg(fd, &msg, MSG_NOSIGNAL) >= 0;
}

bool recv_msg(int fd, VellumMsgHeader& hdr, std::vector<uint8_t>& payload) {
    std::vector<uint8_t> buf(sizeof(VellumMsgHeader) + VELLUM_MAX_PAYLOAD_BYTES);
    const ssize_t n = ::recv(fd, buf.data(), buf.size(), 0);
    if (n < static_cast<ssize_t>(sizeof(VellumMsgHeader))) return false;
    std::memcpy(&hdr, buf.data(), sizeof(hdr));
    if (hdr.magic != VELLUM_PROTOCOL_MAGIC || hdr.version != VELLUM_PROTOCOL_VERSION ||
        static_cast<size_t>(n) != sizeof(VellumMsgHeader) + hdr.payload_len) {
        return false;
    }
    payload.assign(buf.begin() + sizeof(VellumMsgHeader), buf.begin() + n);
    return true;
}

struct GpuStats {
    std::string name;
    std::string gpu_util;
    std::string mem_used;
    std::string mem_total;
    std::string temp_c;
};

std::optional<GpuStats> query_nvidia_gpu() {
    FILE* fp = ::popen(
        "nvidia-smi --query-gpu=name,utilization.gpu,memory.used,memory.total,temperature.gpu "
        "--format=csv,noheader,nounits 2>/dev/null",
        "r");
    if (!fp) return std::nullopt;
    char line[512]{};
    const bool ok = (std::fgets(line, sizeof(line), fp) != nullptr);
    const int rc = ::pclose(fp);
    if (!ok || rc != 0) return std::nullopt;

    std::string s(line);
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
    std::vector<std::string> parts;
    std::stringstream ss(s);
    std::string item;
    while (std::getline(ss, item, ',')) {
        const auto start = item.find_first_not_of(" \t");
        const auto end = item.find_last_not_of(" \t");
        parts.push_back(start == std::string::npos ? "" : item.substr(start, end - start + 1));
    }
    if (parts.size() < 5) return std::nullopt;
    return GpuStats{parts[0], parts[1], parts[2], parts[3], parts[4]};
}

std::string format_uptime(uint64_t sec) {
    const uint64_t h = sec / 3600;
    const uint64_t m = (sec % 3600) / 60;
    const uint64_t s = sec % 60;
    std::ostringstream oss;
    if (h > 0) oss << h << "h ";
    if (h > 0 || m > 0) oss << m << "m ";
    oss << s << "s";
    return oss.str();
}

int connect_and_handshake(const std::string& path) {
    const int fd = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);

    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        ::close(fd);
        return -1;
    }

    VellumHelloPayload hello{.role = VELLUM_ROLE_CLI, .capabilities = 0};
    VellumMsgHeader ack{};
    std::vector<uint8_t> resp;
    if (!send_msg(fd, VELLUM_MSG_HELLO, 1, &hello, sizeof(hello)) ||
        !recv_msg(fd, ack, resp) || ack.type != VELLUM_MSG_HELLO_ACK) {
        ::close(fd);
        return -1;
    }
    return fd;
}

bool fetch_status(const std::string& path, VellumStatusPayload& out) {
    const int fd = connect_and_handshake(path);
    if (fd < 0) return false;
    VellumMsgHeader ack{};
    std::vector<uint8_t> resp;
    const bool ok = send_msg(fd, VELLUM_MSG_CLI_STATUS_REQ, 2, nullptr, 0) &&
                    recv_msg(fd, ack, resp) && ack.type == VELLUM_MSG_CLI_STATUS_RESP &&
                    resp.size() == sizeof(VellumStatusPayload);
    if (ok) {
        std::memcpy(&out, resp.data(), sizeof(out));
    }
    ::close(fd);
    return ok;
}

void render_debug_view(const VellumStatusPayload& st,
                       const std::optional<GpuStats>& gpu,
                       int interval_ms,
                       bool clear_screen) {
    if (clear_screen) {
        std::cout << "\033[2J\033[H";
    }

    const double actual_fps = st.actual_fps_x100 / 100.0;
    const double target_fps = st.target_fps_x100 / 100.0;
    const double avg_decode_ms = st.avg_decode_us / 1000.0;
    const double max_decode_ms = st.max_decode_us / 1000.0;
    const double budget_ms = target_fps > 0.0 ? (1000.0 / target_fps) : 0.0;
    const double budget_pct = budget_ms > 0.0 ? (avg_decode_ms / budget_ms) * 100.0 : 0.0;
    const double cpu_pct = st.cpu_percent_x100 / 100.0;
    const double rss_mib = st.rss_kb / 1024.0;
    const double shm_mib = st.shm_pool_kb / 1024.0;
    const uint64_t total_frames = st.frames_rendered + st.dropped_frames;
    const double drop_pct = total_frames > 0 ? (static_cast<double>(st.dropped_frames) * 100.0 / total_frames) : 0.0;

    std::cout << std::fixed << std::setprecision(2);
    std::cout << "=== vellum debug monitor";
    if (clear_screen) {
        std::cout << " (refresh " << interval_ms << " ms, Ctrl-C to exit)";
    }
    std::cout << " ===\n\n";

    std::cout << "[Pipeline]\n"
              << "  state:           " << (st.paused ? "paused" : "running") << "\n"
              << "  extension:       " << (st.extension_connected ? "connected" : "disconnected") << "\n"
              << "  transport:       " << (st.transport_mode == VELLUM_TRANSPORT_SHM ? "SHM" : "DMABUF") << "\n"
              << "  decoder_backend: " << st.decoder_backend << "\n"
              << "  resolution:      " << st.width << "x" << st.height
              << " (" << st.active_streams << " stream" << (st.active_streams == 1 ? "" : "s") << ")\n"
              << "  generation:      " << st.generation << "\n"
              << "  uptime:          " << format_uptime(st.uptime_sec) << "\n\n";

    std::cout << "[Performance]\n"
              << "  fps:             " << actual_fps << " / " << target_fps << " fps\n"
              << "  decode_time:     " << avg_decode_ms << " ms avg"
              << " (peak " << max_decode_ms << " ms, " << std::setprecision(1) << budget_pct
              << "% of " << std::setprecision(2) << budget_ms << " ms frame budget)\n"
              << "  frames_rendered: " << st.frames_rendered << "\n"
              << "  dropped_frames:  " << st.dropped_frames
              << " (" << std::setprecision(2) << drop_pct << "%)\n\n";

    std::cout << "[Resources (vellumd)]\n"
              << "  cpu_usage:       " << std::setprecision(1) << cpu_pct << "%\n"
              << "  memory_rss:      " << std::setprecision(2) << rss_mib << " MiB (" << st.rss_kb << " KiB)\n"
              << "  shm_frame_pool:  " << shm_mib << " MiB (" << st.shm_pool_kb << " KiB)\n"
              << "  threads:         " << st.thread_count << "\n"
              << "  open_fds:        " << st.open_fds << "\n";

    if (gpu.has_value()) {
        std::cout << "\n[GPU]\n"
                  << "  device:          " << gpu->name << "\n"
                  << "  utilization:     " << gpu->gpu_util << "%\n"
                  << "  vram:            " << gpu->mem_used << " / " << gpu->mem_total << " MiB\n"
                  << "  temperature:     " << gpu->temp_c << " C\n";
    }
    std::cout << std::flush;
}

void print_usage() {
    std::cerr << "Usage:\n"
              << "  vellumctl status\n"
              << "  vellumctl debug [--once] [-i|--interval <ms>]\n"
              << "  vellumctl <pause|resume|reload>\n";
}

}  // namespace

int main(int argc, char** argv) {
    if (argc < 2) {
        print_usage();
        return 2;
    }
    const std::string cmd = argv[1];
    bool debug_once = false;
    int debug_interval_ms = 1000;

    if (cmd == "debug") {
        for (int i = 2; i < argc; ++i) {
            const std::string arg = argv[i];
            if (arg == "--once") {
                debug_once = true;
            } else if ((arg == "-i" || arg == "--interval") && i + 1 < argc) {
                try {
                    debug_interval_ms = std::max(100, std::stoi(argv[++i]));
                } catch (...) {
                    print_usage();
                    return 2;
                }
            } else {
                print_usage();
                return 2;
            }
        }
    } else if (argc != 2 || (cmd != "status" && cmd != "pause" && cmd != "resume" && cmd != "reload")) {
        print_usage();
        return 2;
    }

    const std::string path = socket_path().string();

    if (cmd == "status") {
        VellumStatusPayload st{};
        if (!fetch_status(path, st)) {
            std::cerr << "vellumctl: cannot connect to " << path << " (is vellumd running?)\n";
            return 1;
        }
        std::cout << std::fixed << std::setprecision(1)
                  << "state:           " << (st.paused ? "paused" : "running") << "\n"
                  << "extension:       " << (st.extension_connected ? "connected" : "disconnected") << "\n"
                  << "transport:       " << (st.transport_mode == VELLUM_TRANSPORT_SHM ? "SHM" : "DMABUF") << "\n"
                  << "decoder_backend: " << st.decoder_backend << "\n"
                  << "fps:             " << (st.actual_fps_x100 / 100.0) << " / " << (st.target_fps_x100 / 100.0) << "\n"
                  << "cpu_percent:     " << (st.cpu_percent_x100 / 100.0) << "%\n"
                  << "generation:      " << st.generation << "\n"
                  << "dropped_frames:  " << st.dropped_frames << "\n"
                  << "rss_kb:          " << st.rss_kb << "\n"
                  << "open_fds:        " << st.open_fds << "\n";
    } else if (cmd == "debug") {
        std::signal(SIGINT, handle_sigint);
        std::signal(SIGTERM, handle_sigint);
        const bool is_tty = (::isatty(STDOUT_FILENO) == 1);
        while (g_keep_running) {
            VellumStatusPayload st{};
            if (!fetch_status(path, st)) {
                if (debug_once) {
                    std::cerr << "vellumctl: cannot connect to " << path << " (is vellumd running?)\n";
                    return 1;
                }
                if (is_tty) std::cout << "\033[2J\033[H";
                std::cout << "=== vellum debug monitor (waiting for vellumd at " << path << "...) ===\n" << std::flush;
            } else {
                const auto gpu = query_nvidia_gpu();
                render_debug_view(st, gpu, debug_interval_ms, !debug_once && is_tty);
                if (debug_once) break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(debug_interval_ms));
        }
    } else {
        const int fd = connect_and_handshake(path);
        if (fd < 0) {
            std::cerr << "vellumctl: cannot connect to " << path << " (is vellumd running?)\n";
            return 1;
        }
        VellumCliCmdPayload payload{};
        if (cmd == "pause") payload.cmd = VELLUM_CLI_PAUSE;
        else if (cmd == "resume") payload.cmd = VELLUM_CLI_RESUME;
        else payload.cmd = VELLUM_CLI_RELOAD;

        VellumMsgHeader ack{};
        std::vector<uint8_t> resp;
        if (!send_msg(fd, VELLUM_MSG_CLI_CMD_REQ, 2, &payload, sizeof(payload)) ||
            !recv_msg(fd, ack, resp) || ack.type != VELLUM_MSG_CLI_CMD_RESP ||
            resp.size() != sizeof(VellumCliCmdRespPayload)) {
            std::cerr << "vellumctl: command failed\n";
            ::close(fd);
            return 1;
        }
        VellumCliCmdRespPayload r{};
        std::memcpy(&r, resp.data(), sizeof(r));
        ::close(fd);
        if (r.status_code != 0) {
            std::cerr << "vellumctl: daemon returned error " << r.status_code << "\n";
            return 1;
        }
        std::cout << "ok\n";
    }

    return 0;
}
