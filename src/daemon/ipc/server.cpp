#include "daemon/ipc/server.hpp"

#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <cerrno>
#include <cstdlib>
#include <cstring>

namespace vellum {

namespace {

constexpr size_t kMaxFdsPerMsg = 8;

}  // namespace

IpcMessage::~IpcMessage() {
    for (int fd : fds) {
        if (fd >= 0) ::close(fd);
    }
}

IpcMessage::IpcMessage(IpcMessage&& other) noexcept
    : header(other.header), payload(std::move(other.payload)), fds(std::move(other.fds)) {
    other.fds.clear();
}

IpcMessage& IpcMessage::operator=(IpcMessage&& other) noexcept {
    if (this != &other) {
        for (int fd : fds) {
            if (fd >= 0) ::close(fd);
        }
        header = other.header;
        payload = std::move(other.payload);
        fds = std::move(other.fds);
        other.fds.clear();
    }
    return *this;
}

std::filesystem::path default_socket_path() {
    if (const char* runtime_dir = std::getenv("XDG_RUNTIME_DIR"); runtime_dir && *runtime_dir) {
        return std::filesystem::path(runtime_dir) / "vellum.sock";
    }
    return std::filesystem::path("/tmp/vellum.sock");
}

IpcServer::~IpcServer() {
    close();
}

bool IpcServer::listen(const std::filesystem::path& socket_path, std::string& error_out) {
    close();

    listen_fd_ = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (listen_fd_ < 0) {
        error_out = std::string("socket() failed: ") + std::strerror(errno);
        return false;
    }

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    const std::string path_str = socket_path.string();
    if (path_str.size() >= sizeof(addr.sun_path)) {
        error_out = "socket path exceeds sockaddr_un limit";
        close();
        return false;
    }
    std::memcpy(addr.sun_path, path_str.c_str(), path_str.size() + 1);

    ::unlink(path_str.c_str());
    if (::bind(listen_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        error_out = std::string("bind() failed: ") + std::strerror(errno);
        close();
        return false;
    }

    ::chmod(path_str.c_str(), 0600);
    if (::listen(listen_fd_, 8) != 0) {
        error_out = std::string("listen() failed: ") + std::strerror(errno);
        close();
        return false;
    }

    socket_path_ = socket_path;
    return true;
}

void IpcServer::close() {
    if (extension_fd_ >= 0) {
        ::close(extension_fd_);
        extension_fd_ = -1;
    }
    if (listen_fd_ >= 0) {
        ::close(listen_fd_);
        listen_fd_ = -1;
    }
    if (!socket_path_.empty()) {
        ::unlink(socket_path_.c_str());
        socket_path_.clear();
    }
}

void IpcServer::poll_once(int timeout_ms, const IpcCallbacks& callbacks) {
    if (listen_fd_ < 0) return;

    std::vector<pollfd> pfds;
    pfds.push_back(pollfd{.fd = listen_fd_, .events = POLLIN, .revents = 0});
    if (extension_fd_ >= 0) {
        pfds.push_back(pollfd{.fd = extension_fd_, .events = POLLIN, .revents = 0});
    }

    const int rc = ::poll(pfds.data(), pfds.size(), timeout_ms);
    if (rc <= 0) return;

    if (pfds[0].revents & POLLIN) {
        handle_new_connection(callbacks);
    }
    if (pfds.size() > 1 && (pfds[1].revents & (POLLIN | POLLHUP | POLLERR))) {
        handle_extension_message(callbacks);
    }
}

bool IpcServer::send_to_extension(VellumMsgType type,
                                  const void* payload,
                                  uint32_t payload_len,
                                  const std::vector<int>& fds) {
    if (extension_fd_ < 0) return false;
    return send_packet(extension_fd_, type, payload, payload_len, fds);
}

bool IpcServer::send_packet(int fd,
                            VellumMsgType type,
                            const void* payload,
                            uint32_t payload_len,
                            const std::vector<int>& fds) {
    if (payload_len > VELLUM_MAX_PAYLOAD_BYTES || fds.size() > kMaxFdsPerMsg) {
        return false;
    }

    VellumMsgHeader hdr{};
    hdr.magic = VELLUM_PROTOCOL_MAGIC;
    hdr.version = VELLUM_PROTOCOL_VERSION;
    hdr.type = static_cast<uint16_t>(type);
    hdr.seq = next_seq_++;
    hdr.payload_len = payload_len;

    iovec iov[2]{};
    iov[0].iov_base = &hdr;
    iov[0].iov_len = sizeof(hdr);
    size_t iov_count = 1;
    if (payload && payload_len > 0) {
        iov[1].iov_base = const_cast<void*>(payload);
        iov[1].iov_len = payload_len;
        iov_count = 2;
    }

    msghdr msg{};
    msg.msg_iov = iov;
    msg.msg_iovlen = iov_count;

    alignas(cmsghdr) char cmsg_buf[CMSG_SPACE(sizeof(int) * kMaxFdsPerMsg)]{};
    if (!fds.empty()) {
        msg.msg_control = cmsg_buf;
        msg.msg_controllen = CMSG_SPACE(sizeof(int) * fds.size());
        cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
        cmsg->cmsg_level = SOL_SOCKET;
        cmsg->cmsg_type = SCM_RIGHTS;
        cmsg->cmsg_len = CMSG_LEN(sizeof(int) * fds.size());
        std::memcpy(CMSG_DATA(cmsg), fds.data(), sizeof(int) * fds.size());
    }

    return ::sendmsg(fd, &msg, MSG_NOSIGNAL) >= 0;
}

bool IpcServer::recv_packet(int fd, IpcMessage& out_msg) {
    std::vector<uint8_t> buf(sizeof(VellumMsgHeader) + VELLUM_MAX_PAYLOAD_BYTES);
    iovec iov{.iov_base = buf.data(), .iov_len = buf.size()};

    alignas(cmsghdr) char cmsg_buf[CMSG_SPACE(sizeof(int) * kMaxFdsPerMsg)]{};
    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = cmsg_buf;
    msg.msg_controllen = sizeof(cmsg_buf);

    const ssize_t n = ::recvmsg(fd, &msg, MSG_CMSG_CLOEXEC);
    if (n < static_cast<ssize_t>(sizeof(VellumMsgHeader))) {
        return false;
    }

    for (cmsghdr* cmsg = CMSG_FIRSTHDR(&msg); cmsg != nullptr; cmsg = CMSG_NXTHDR(&msg, cmsg)) {
        if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS) {
            const size_t fd_bytes = cmsg->cmsg_len - CMSG_LEN(0);
            const size_t count = fd_bytes / sizeof(int);
            const auto* raw_fds = reinterpret_cast<const int*>(CMSG_DATA(cmsg));
            out_msg.fds.insert(out_msg.fds.end(), raw_fds, raw_fds + count);
        }
    }

    std::memcpy(&out_msg.header, buf.data(), sizeof(VellumMsgHeader));
    if (out_msg.header.magic != VELLUM_PROTOCOL_MAGIC ||
        out_msg.header.version != VELLUM_PROTOCOL_VERSION ||
        out_msg.header.payload_len > VELLUM_MAX_PAYLOAD_BYTES ||
        static_cast<size_t>(n) != sizeof(VellumMsgHeader) + out_msg.header.payload_len) {
        return false;
    }

    out_msg.payload.assign(buf.begin() + sizeof(VellumMsgHeader), buf.begin() + n);
    return true;
}

void IpcServer::handle_new_connection(const IpcCallbacks& callbacks) {
    const int client_fd = ::accept4(listen_fd_, nullptr, nullptr, SOCK_CLOEXEC);
    if (client_fd < 0) return;

    IpcMessage hello;
    if (!recv_packet(client_fd, hello) ||
        hello.header.type != VELLUM_MSG_HELLO ||
        hello.payload.size() != sizeof(VellumHelloPayload)) {
        ::close(client_fd);
        return;
    }

    VellumHelloPayload hp{};
    std::memcpy(&hp, hello.payload.data(), sizeof(hp));

    if (hp.role == VELLUM_ROLE_EXTENSION) {
        if (extension_fd_ >= 0) {
            ::close(extension_fd_);
        }
        extension_fd_ = client_fd;
        send_packet(extension_fd_, VELLUM_MSG_HELLO_ACK, nullptr, 0, {});
        return;
    }

    if (hp.role == VELLUM_ROLE_CLI) {
        send_packet(client_fd, VELLUM_MSG_HELLO_ACK, nullptr, 0, {});
        IpcMessage req;
        if (recv_packet(client_fd, req)) {
            if (req.header.type == VELLUM_MSG_CLI_STATUS_REQ && callbacks.on_status) {
                const VellumStatusPayload st = callbacks.on_status();
                send_packet(client_fd, VELLUM_MSG_CLI_STATUS_RESP, &st, sizeof(st), {});
            } else if (req.header.type == VELLUM_MSG_CLI_CMD_REQ &&
                       req.payload.size() == sizeof(VellumCliCmdPayload) &&
                       callbacks.on_cli_cmd) {
                VellumCliCmdPayload cmd{};
                std::memcpy(&cmd, req.payload.data(), sizeof(cmd));
                VellumCliCmdRespPayload resp{
                    .status_code = callbacks.on_cli_cmd(static_cast<VellumCliCmd>(cmd.cmd)),
                };
                send_packet(client_fd, VELLUM_MSG_CLI_CMD_RESP, &resp, sizeof(resp), {});
            }
        }
    }

    ::close(client_fd);
}

void IpcServer::handle_extension_message(const IpcCallbacks& callbacks) {
    IpcMessage msg;
    if (!recv_packet(extension_fd_, msg)) {
        ::close(extension_fd_);
        extension_fd_ = -1;
        if (callbacks.on_extension_disconnected) {
            callbacks.on_extension_disconnected();
        }
        return;
    }

    switch (msg.header.type) {
        case VELLUM_MSG_SET_POLICY:
            if (msg.payload.size() == sizeof(VellumSetPolicyPayload) && callbacks.on_set_policy) {
                VellumSetPolicyPayload p{};
                std::memcpy(&p, msg.payload.data(), sizeof(p));
                callbacks.on_set_policy(p);
            }
            break;
        case VELLUM_MSG_RELEASE_SLOT:
            if (msg.payload.size() == sizeof(VellumReleaseSlotPayload) && callbacks.on_release_slot) {
                VellumReleaseSlotPayload p{};
                std::memcpy(&p, msg.payload.data(), sizeof(p));
                int fence_fd = -1;
                if (p.has_release_fence_fd && !msg.fds.empty()) {
                    fence_fd = msg.fds.front();
                    msg.fds.front() = -1;  // transfer ownership to callback
                }
                callbacks.on_release_slot(p, fence_fd);
            }
            break;
        case VELLUM_MSG_FALLBACK_SHM:
            if (msg.payload.size() == sizeof(VellumFallbackShmPayload) && callbacks.on_fallback_shm) {
                VellumFallbackShmPayload p{};
                std::memcpy(&p, msg.payload.data(), sizeof(p));
                callbacks.on_fallback_shm(p);
            }
            break;
        default:
            break;
    }
}

}  // namespace vellum
