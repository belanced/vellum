#include "daemon/pool/buffer_pool.hpp"

#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cstring>

#include "daemon/ipc/server.hpp"

namespace vellum {

ShmPool::~ShmPool() {
    reset();
}

bool ShmPool::allocate(const std::string& connector,
                       uint32_t generation,
                       uint32_t slot_count,
                       uint32_t width,
                       uint32_t height,
                       uint32_t stride,
                       uint32_t drm_format) {
    reset();

    if (slot_count == 0 || width == 0 || height == 0 || stride == 0) {
        return false;
    }

    const uint64_t slot_bytes = static_cast<uint64_t>(stride) * static_cast<uint64_t>(height);
    const uint64_t total_bytes = slot_bytes * static_cast<uint64_t>(slot_count);

    const int fd = ::memfd_create("vellum-shm", MFD_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    if (::ftruncate(fd, static_cast<off_t>(total_bytes)) != 0) {
        ::close(fd);
        return false;
    }

    void* ptr = ::mmap(nullptr, static_cast<size_t>(total_bytes), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (ptr == MAP_FAILED) {
        ::close(fd);
        return false;
    }

    connector_ = connector;
    generation_ = generation;
    slot_count_ = slot_count;
    width_ = width;
    height_ = height;
    stride_ = stride;
    drm_format_ = drm_format;
    slot_size_ = slot_bytes;
    total_size_ = total_bytes;
    memfd_ = fd;
    mapped_ = ptr;
    return true;
}

void ShmPool::reset() {
    if (mapped_ != nullptr && mapped_ != MAP_FAILED) {
        ::munmap(mapped_, static_cast<size_t>(total_size_));
    }
    mapped_ = nullptr;
    if (memfd_ >= 0) {
        ::close(memfd_);
        memfd_ = -1;
    }
    total_size_ = 0;
    slot_size_ = 0;
    slot_count_ = 0;
}

uint8_t* ShmPool::slot_data(uint32_t slot_id) {
    if (mapped_ == nullptr || slot_id >= slot_count_) {
        return nullptr;
    }
    return static_cast<uint8_t*>(mapped_) + slot_offset(slot_id);
}

VellumAllocPoolPayload ShmPool::make_alloc_payload() const {
    VellumAllocPoolPayload p{};
    std::strncpy(p.connector, connector_.c_str(), sizeof(p.connector) - 1);
    p.generation = generation_;
    p.slot_count = slot_count_;
    p.width = width_;
    p.height = height_;
    p.drm_format = drm_format_;
    p.transport_mode = VELLUM_TRANSPORT_SHM;
    p.shm_slot_stride = stride_;
    p.shm_total_size = total_size_;
    return p;
}

bool send_alloc_pool_shm(IpcServer& server, const ShmPool& pool) {
    if (pool.memfd() < 0) return false;
    const VellumAllocPoolPayload payload = pool.make_alloc_payload();
    return server.send_to_extension(VELLUM_MSG_ALLOC_POOL, &payload, sizeof(payload), {pool.memfd()});
}

bool send_dmabuf_frame_ready(IpcServer& server, const std::string& connector, const DmaBufFrame& frame) {
    VellumSlotDesc desc{};
    std::strncpy(desc.connector, connector.c_str(), sizeof(desc.connector) - 1);
    desc.slot_id = frame.slot_id;
    desc.generation = frame.generation;
    desc.width = frame.width;
    desc.height = frame.height;
    desc.drm_format = frame.drm_format;
    desc.plane_count = std::clamp(frame.plane_count, 1U, VELLUM_MAX_PLANES);
    desc.modifier = frame.modifier;
    for (uint32_t i = 0; i < desc.plane_count; ++i) {
        desc.offsets[i] = frame.offsets[i];
        desc.strides[i] = frame.strides[i];
    }
    desc.pts_ns = frame.pts_ns;
    desc.dmabuf_fd_count = static_cast<uint32_t>(frame.dmabuf_fds.size());
    desc.has_sync_fd = frame.sync_fd >= 0 ? 1U : 0U;

    std::vector<int> fds = frame.dmabuf_fds;
    if (frame.sync_fd >= 0) {
        fds.push_back(frame.sync_fd);
    }
    return server.send_to_extension(VELLUM_MSG_FRAME_READY, &desc, sizeof(desc), fds);
}

bool send_shm_frame_ready(IpcServer& server,
                          const std::string& connector,
                          uint32_t slot_id,
                          uint32_t generation,
                          uint32_t width,
                          uint32_t height,
                          uint32_t stride,
                          uint32_t drm_format,
                          uint64_t shm_offset,
                          uint64_t pts_ns) {
    VellumSlotDesc desc{};
    std::strncpy(desc.connector, connector.c_str(), sizeof(desc.connector) - 1);
    desc.slot_id = slot_id;
    desc.generation = generation;
    desc.width = width;
    desc.height = height;
    desc.drm_format = drm_format;
    desc.plane_count = 1;
    desc.strides[0] = stride;
    desc.shm_offset = shm_offset;
    desc.pts_ns = pts_ns;
    desc.dmabuf_fd_count = 0;
    desc.has_sync_fd = 0;
    return server.send_to_extension(VELLUM_MSG_FRAME_READY, &desc, sizeof(desc), {});
}

}  // namespace vellum
