#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <thread>
#include <vector>

#include "daemon/ipc/server.hpp"
#include "daemon/policy/policy.hpp"
#include "daemon/pool/buffer_pool.hpp"
#include "daemon/pool/ring_pool.hpp"

#define CHECK(cond)                                                                        \
    do {                                                                                   \
        if (!(cond)) {                                                                     \
            std::cerr << "CHECK failed at line " << __LINE__ << ": " << #cond << "\n";     \
            std::exit(1);                                                                  \
        }                                                                                  \
    } while (0)

namespace {

bool client_send(int fd, VellumMsgType type, uint32_t seq, const void* payload, uint32_t len, const std::vector<int>& fds = {}) {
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
    size_t iov_count = 1;
    if (payload && len > 0) {
        iov[1].iov_base = const_cast<void*>(payload);
        iov[1].iov_len = len;
        iov_count = 2;
    }

    msghdr msg{};
    msg.msg_iov = iov;
    msg.msg_iovlen = iov_count;

    alignas(cmsghdr) char cmsg_buf[CMSG_SPACE(sizeof(int) * 8)]{};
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

bool client_recv(int fd, VellumMsgHeader& hdr, std::vector<uint8_t>& payload, std::vector<int>& fds) {
    std::vector<uint8_t> buf(sizeof(VellumMsgHeader) + VELLUM_MAX_PAYLOAD_BYTES);
    iovec iov{.iov_base = buf.data(), .iov_len = buf.size()};
    alignas(cmsghdr) char cmsg_buf[CMSG_SPACE(sizeof(int) * 8)]{};

    msghdr msg{};
    msg.msg_iov = &iov;
    msg.msg_iovlen = 1;
    msg.msg_control = cmsg_buf;
    msg.msg_controllen = sizeof(cmsg_buf);

    const ssize_t n = ::recvmsg(fd, &msg, MSG_CMSG_CLOEXEC);
    if (n < static_cast<ssize_t>(sizeof(VellumMsgHeader))) return false;

    for (cmsghdr* cmsg = CMSG_FIRSTHDR(&msg); cmsg != nullptr; cmsg = CMSG_NXTHDR(&msg, cmsg)) {
        if (cmsg->cmsg_level == SOL_SOCKET && cmsg->cmsg_type == SCM_RIGHTS) {
            const size_t count = (cmsg->cmsg_len - CMSG_LEN(0)) / sizeof(int);
            const auto* raw = reinterpret_cast<const int*>(CMSG_DATA(cmsg));
            fds.insert(fds.end(), raw, raw + count);
        }
    }

    std::memcpy(&hdr, buf.data(), sizeof(hdr));
    payload.assign(buf.begin() + sizeof(VellumMsgHeader), buf.begin() + n);
    return true;
}

}  // namespace

int main() {
    const std::filesystem::path sock_path = "/tmp/vellum-test-ipc-sync.sock";
    vellum::IpcServer server;
    std::string err;
    CHECK(server.listen(sock_path, err));

    vellum::RingPool pool("DP-1", 3, 50);
    vellum::PolicyEngine policy;

    vellum::IpcCallbacks callbacks{
        .on_status = nullptr,
        .on_cli_cmd = nullptr,
        .on_set_policy = nullptr,
        .on_release_slot = [&](const VellumReleaseSlotPayload& p, int fence_fd) {
            pool.release_from_shell(p.slot_id, p.generation, fence_fd);
        },
        .on_fallback_shm = [&](const VellumFallbackShmPayload& p) {
            if (p.generation == pool.generation()) {
                policy.set_transport_mode(VELLUM_TRANSPORT_SHM);
            }
        },
        .on_extension_disconnected = nullptr,
    };

    const int client_fd = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
    CHECK(client_fd >= 0);

    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, sock_path.c_str(), sizeof(addr.sun_path) - 1);
    CHECK(::connect(client_fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) == 0);

    VellumHelloPayload hello{.role = VELLUM_ROLE_EXTENSION, .capabilities = 0};
    CHECK(client_send(client_fd, VELLUM_MSG_HELLO, 1, &hello, sizeof(hello)));
    server.poll_once(50, callbacks);
    CHECK(server.has_extension_client());

    VellumMsgHeader hdr{};
    std::vector<uint8_t> payload;
    std::vector<int> fds;
    CHECK(client_recv(client_fd, hdr, payload, fds));
    CHECK(hdr.type == VELLUM_MSG_HELLO_ACK);

    // 1. ALLOC_POOL SHM memfd transfer via SCM_RIGHTS
    vellum::ShmPool shm;
    CHECK(shm.allocate("DP-1", pool.generation(), 3, 64, 64, 256, 0x34325258U));
    std::memset(shm.slot_data(0), 0xAB, 256);
    CHECK(vellum::send_alloc_pool_shm(server, shm));

    fds.clear();
    CHECK(client_recv(client_fd, hdr, payload, fds));
    CHECK(hdr.type == VELLUM_MSG_ALLOC_POOL);
    CHECK(payload.size() == sizeof(VellumAllocPoolPayload));
    CHECK(fds.size() == 1);

    VellumAllocPoolPayload alloc{};
    std::memcpy(&alloc, payload.data(), sizeof(alloc));
    void* mapped = ::mmap(nullptr, static_cast<size_t>(alloc.shm_total_size), PROT_READ, MAP_SHARED, fds[0], 0);
    CHECK(mapped != MAP_FAILED);
    CHECK(static_cast<const uint8_t*>(mapped)[0] == 0xAB);
    CHECK(static_cast<const uint8_t*>(mapped)[255] == 0xAB);
    ::munmap(mapped, static_cast<size_t>(alloc.shm_total_size));
    ::close(fds[0]);

    // 2. FRAME_READY DMA-BUF + explicit sync_fd via SCM_RIGHTS
    auto s0 = pool.acquire_for_decode();
    CHECK(s0.has_value());
    CHECK(pool.mark_ready_queued(*s0, 123456));
    auto ready0 = pool.acquire_ready_for_shell();
    CHECK(ready0.has_value() && *ready0 == *s0);

    int dummy_dmabuf = ::memfd_create("dummy-dmabuf", MFD_CLOEXEC);
    int acquire_sync = ::eventfd(1, EFD_CLOEXEC | EFD_NONBLOCK);
    CHECK(dummy_dmabuf >= 0 && acquire_sync >= 0);

    vellum::DmaBufFrame frame{};
    frame.slot_id = *s0;
    frame.generation = pool.generation();
    frame.width = 64;
    frame.height = 64;
    frame.drm_format = 0x34325258U;
    frame.plane_count = 1;
    frame.strides[0] = 256;
    frame.pts_ns = 123456;
    frame.dmabuf_fds = {dummy_dmabuf};
    frame.sync_fd = acquire_sync;
    CHECK(vellum::send_dmabuf_frame_ready(server, "DP-1", frame));
    ::close(dummy_dmabuf);
    ::close(acquire_sync);

    fds.clear();
    CHECK(client_recv(client_fd, hdr, payload, fds));
    CHECK(hdr.type == VELLUM_MSG_FRAME_READY);
    CHECK(payload.size() == sizeof(VellumSlotDesc));
    CHECK(fds.size() == 2);
    for (int fd : fds) ::close(fd);

    // 3. RELEASE_SLOT with explicit release_fence_fd (stays HeldByShell until signaled)
    int release_fence = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    CHECK(release_fence >= 0);

    VellumReleaseSlotPayload rel{};
    std::strncpy(rel.connector, "DP-1", sizeof(rel.connector) - 1);
    rel.slot_id = *s0;
    rel.generation = pool.generation();
    rel.has_release_fence_fd = 1;
    CHECK(client_send(client_fd, VELLUM_MSG_RELEASE_SLOT, 2, &rel, sizeof(rel), {release_fence}));
    server.poll_once(50, callbacks);
    CHECK(pool.slot_state(*s0) == vellum::SlotState::HeldByShell);

    uint64_t one = 1;
    CHECK(::write(release_fence, &one, sizeof(one)) == sizeof(one));
    pool.poll_fences();
    CHECK(pool.slot_state(*s0) == vellum::SlotState::Free);
    ::close(release_fence);

    // 4. Unsignaled release_fence_fd triggers watchdog timeout (50 ms)
    auto s1 = pool.acquire_for_decode();
    CHECK(s1.has_value());
    CHECK(pool.mark_ready_queued(*s1, 223456));
    auto ready1 = pool.acquire_ready_for_shell();
    CHECK(ready1.has_value());

    int stalled_fence = ::eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    CHECK(stalled_fence >= 0);
    rel.slot_id = *s1;
    CHECK(client_send(client_fd, VELLUM_MSG_RELEASE_SLOT, 3, &rel, sizeof(rel), {stalled_fence}));
    server.poll_once(50, callbacks);
    CHECK(pool.slot_state(*s1) == vellum::SlotState::HeldByShell);

    std::this_thread::sleep_for(std::chrono::milliseconds(65));
    pool.poll_fences();
    CHECK(pool.slot_state(*s1) == vellum::SlotState::Free);
    CHECK(pool.fence_timeouts() == 1);
    ::close(stalled_fence);

    // 5. FALLBACK_SHM latches SHM mode on daemon policy
    VellumFallbackShmPayload fb{};
    std::strncpy(fb.connector, "DP-1", sizeof(fb.connector) - 1);
    fb.generation = pool.generation();
    fb.consecutive_failures = 3;
    fb.last_error_code = -1;
    CHECK(client_send(client_fd, VELLUM_MSG_FALLBACK_SHM, 4, &fb, sizeof(fb)));
    server.poll_once(50, callbacks);
    CHECK(policy.transport_mode() == VELLUM_TRANSPORT_SHM);

    ::close(client_fd);
    server.close();
    std::cout << "test_ipc_sync: all assertions passed\n";
    return 0;
}
