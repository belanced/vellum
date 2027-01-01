#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "vellum/protocol.h"

namespace vellum {

class IpcServer;

struct DmaBufFrame {
    uint32_t slot_id = 0;
    uint32_t generation = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t drm_format = 0;
    uint64_t modifier = 0;
    uint32_t plane_count = 1;
    uint32_t offsets[VELLUM_MAX_PLANES]{};
    uint32_t strides[VELLUM_MAX_PLANES]{};
    uint64_t pts_ns = 0;
    std::vector<int> dmabuf_fds;
    int sync_fd = -1;
};

class ShmPool {
public:
    ShmPool() = default;
    ~ShmPool();

    ShmPool(const ShmPool&) = delete;
    ShmPool& operator=(const ShmPool&) = delete;

    bool allocate(const std::string& connector,
                  uint32_t generation,
                  uint32_t slot_count,
                  uint32_t width,
                  uint32_t height,
                  uint32_t stride,
                  uint32_t drm_format);
    void reset();

    int memfd() const { return memfd_; }
    uint32_t generation() const { return generation_; }
    uint64_t slot_offset(uint32_t slot_id) const { return static_cast<uint64_t>(slot_id) * slot_size_; }
    uint64_t total_size() const { return total_size_; }
    uint8_t* slot_data(uint32_t slot_id);

    VellumAllocPoolPayload make_alloc_payload() const;

private:
    std::string connector_;
    uint32_t generation_ = 0;
    uint32_t slot_count_ = 0;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    uint32_t stride_ = 0;
    uint32_t drm_format_ = 0;
    uint64_t slot_size_ = 0;
    uint64_t total_size_ = 0;
    int memfd_ = -1;
    void* mapped_ = nullptr;
};

bool send_alloc_pool_shm(IpcServer& server, const ShmPool& pool);
bool send_dmabuf_frame_ready(IpcServer& server, const std::string& connector, const DmaBufFrame& frame);
bool send_shm_frame_ready(IpcServer& server,
                          const std::string& connector,
                          uint32_t slot_id,
                          uint32_t generation,
                          uint32_t width,
                          uint32_t height,
                          uint32_t stride,
                          uint32_t drm_format,
                          uint64_t shm_offset,
                          uint64_t pts_ns);

}  // namespace vellum
