#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

#include "vellum/protocol.h"

namespace vellum {

struct IpcMessage {
    VellumMsgHeader header{};
    std::vector<uint8_t> payload;
    std::vector<int> fds;

    IpcMessage() = default;
    ~IpcMessage();

    IpcMessage(IpcMessage&& other) noexcept;
    IpcMessage& operator=(IpcMessage&& other) noexcept;
    IpcMessage(const IpcMessage&) = delete;
    IpcMessage& operator=(const IpcMessage&) = delete;
};

struct IpcCallbacks {
    std::function<VellumStatusPayload()> on_status;
    std::function<int32_t(VellumCliCmd)> on_cli_cmd;
    std::function<void(const VellumSetPolicyPayload&)> on_set_policy;
    std::function<void(const VellumReleaseSlotPayload&, int release_fence_fd)> on_release_slot;
    std::function<void(const VellumFallbackShmPayload&)> on_fallback_shm;
    std::function<void()> on_extension_disconnected;
};

std::filesystem::path default_socket_path();

class IpcServer {
public:
    IpcServer() = default;
    ~IpcServer();

    IpcServer(const IpcServer&) = delete;
    IpcServer& operator=(const IpcServer&) = delete;

    bool listen(const std::filesystem::path& socket_path, std::string& error_out);
    void close();

    // Poll listening socket and connected clients once.
    void poll_once(int timeout_ms, const IpcCallbacks& callbacks);

    bool send_to_extension(VellumMsgType type,
                           const void* payload,
                           uint32_t payload_len,
                           const std::vector<int>& fds = {});

    bool has_extension_client() const { return extension_fd_ >= 0; }

private:
    bool send_packet(int fd,
                     VellumMsgType type,
                     const void* payload,
                     uint32_t payload_len,
                     const std::vector<int>& fds);
    bool recv_packet(int fd, IpcMessage& out_msg);
    void handle_new_connection(const IpcCallbacks& callbacks);
    void handle_extension_message(const IpcCallbacks& callbacks);

    std::filesystem::path socket_path_;
    int listen_fd_ = -1;
    int extension_fd_ = -1;
    uint32_t next_seq_ = 1;
};

}  // namespace vellum
