#include "daemon/pool/output_manager.hpp"

#include <unistd.h>

#include <algorithm>
#include <iostream>

namespace vellum {

namespace {

constexpr uint32_t kDrmFormatXrgb8888 = 0x34325258U;

}  // namespace

bool OutputManager::open_stream(OutputStream& stream, const Config& cfg) {
    stream.pool_announced = false;
    stream.last_sent_pts_ns = 0;
    stream.fps_cap = cfg.fps_cap;

    if (stream.media_path.empty()) {
        stream.decoder.close();
        stream.shm_pool.reset();
        return false;
    }

    std::string err;
    if (!stream.decoder.open(stream.media_path, cfg.decoder, cfg.software_threads, err)) {
        std::cerr << "[vellumd] output '" << stream.connector << "' failed to open '"
                  << stream.media_path << "': " << err << "\n";
        stream.shm_pool.reset();
        return false;
    }

    const uint32_t stride = stream.decoder.width() * 4U;
    if (!stream.shm_pool.allocate(stream.connector, stream.ring_pool.generation(),
                                  stream.ring_pool.slot_count(), stream.decoder.width(),
                                  stream.decoder.height(), stride, kDrmFormatXrgb8888)) {
        std::cerr << "[vellumd] output '" << stream.connector << "' failed to allocate SHM pool\n";
        return false;
    }

    std::cout << "[vellumd] output '" << stream.connector << "' opened " << stream.media_path
              << " (" << stream.decoder.width() << "x" << stream.decoder.height() << " @ "
              << stream.decoder.nominal_fps() << " fps, backend=" << stream.decoder.active_backend()
              << ")\n";
    return true;
}

void OutputManager::configure(const Config& cfg) {
    last_config_ = cfg;
    streams_.clear();
    ++generation_;

    panoramic_ = (cfg.scaling == VELLUM_SCALE_PANORAMIC && !cfg.panoramic_media.empty());
    if (panoramic_) {
        auto stream = std::make_unique<OutputStream>("panoramic", cfg.panoramic_media, cfg.fence_timeout_ms);
        while (stream->ring_pool.generation() < generation_) {
            stream->ring_pool.bump_generation();
        }
        open_stream(*stream, cfg);
        streams_["panoramic"] = std::move(stream);
        return;
    }

    if (!cfg.default_media.empty()) {
        auto stream = std::make_unique<OutputStream>("*", cfg.default_media, cfg.fence_timeout_ms);
        while (stream->ring_pool.generation() < generation_) {
            stream->ring_pool.bump_generation();
        }
        open_stream(*stream, cfg);
        streams_["*"] = std::move(stream);
        return;
    }

    for (const auto& [connector, media] : cfg.output_media) {
        auto stream = std::make_unique<OutputStream>(connector, media, cfg.fence_timeout_ms);
        while (stream->ring_pool.generation() < generation_) {
            stream->ring_pool.bump_generation();
        }
        open_stream(*stream, cfg);
        streams_[connector] = std::move(stream);
    }
}

void OutputManager::bump_all_generations() {
    ++generation_;
    for (auto& [_, stream] : streams_) {
        while (stream->ring_pool.generation() < generation_) {
            stream->ring_pool.bump_generation();
        }
        stream->pool_announced = false;
        stream->last_sent_pts_ns = 0;
        if (stream->decoder.is_open()) {
            const uint32_t stride = stream->decoder.width() * 4U;
            stream->shm_pool.allocate(stream->connector, stream->ring_pool.generation(),
                                      stream->ring_pool.slot_count(), stream->decoder.width(),
                                      stream->decoder.height(), stride, kDrmFormatXrgb8888);
        }
    }
}

void OutputManager::reset_announcements() {
    for (auto& [_, stream] : streams_) {
        stream->pool_announced = false;
    }
}

void OutputManager::set_global_paused(bool paused) {
    global_paused_ = paused;
}

bool OutputManager::is_stream_paused(const std::string& connector) const {
    if (global_paused_) return true;
    const auto it = streams_.find(connector);
    if (it == streams_.end()) return true;
    return it->second->paused;
}

void OutputManager::apply_policy(const VellumSetPolicyPayload& p) {
    const std::string conn(p.connector);
    if (conn.empty() || conn == "*" || conn == "default") {
        global_paused_ = (p.paused != 0);
        if (p.fps_cap > 0) {
            for (auto& [_, stream] : streams_) {
                stream->fps_cap = p.fps_cap;
            }
        }
        return;
    }

    auto it = streams_.find(panoramic_ ? "panoramic" : conn);
    if (it == streams_.end()) return;
    it->second->paused = (p.paused != 0);
    if (p.fps_cap > 0) {
        it->second->fps_cap = p.fps_cap;
    }
}

bool OutputManager::release_slot(const VellumReleaseSlotPayload& p, int release_fence_fd) {
    const std::string conn(p.connector);
    auto it = streams_.find(panoramic_ ? "panoramic" : conn);
    if (it == streams_.end() && streams_.size() == 1) {
        it = streams_.begin();
    }
    if (it == streams_.end()) {
        if (release_fence_fd >= 0) ::close(release_fence_fd);
        return false;
    }
    return it->second->ring_pool.release_from_shell(p.slot_id, p.generation, release_fence_fd);
}

void OutputManager::poll_all_fences() {
    for (auto& [_, stream] : streams_) {
        stream->ring_pool.poll_fences();
    }
}

int OutputManager::pump_frames(IpcServer& server) {
    poll_all_fences();
    if (global_paused_ || !server.has_extension_client() || streams_.empty()) {
        return 100;
    }

    using Clock = std::chrono::steady_clock;
    const auto now = Clock::now();
    int min_wait_ms = 100;

    for (auto& [_, stream] : streams_) {
        if (stream->paused || !stream->decoder.is_open() || stream->shm_pool.memfd() < 0) {
            continue;
        }

        if (!stream->pool_announced) {
            if (send_alloc_pool_shm(server, stream->shm_pool)) {
                stream->pool_announced = true;
            }
        }

        if (now < stream->next_frame_at) {
            const int wait_ms = static_cast<int>(
                std::chrono::duration_cast<std::chrono::milliseconds>(stream->next_frame_at - now).count());
            min_wait_ms = std::min(min_wait_ms, std::clamp(wait_ms, 1, 50));
            continue;
        }

        double target_fps = stream->decoder.nominal_fps() > 1.0 ? stream->decoder.nominal_fps() : 30.0;
        if (stream->fps_cap > 0) {
            target_fps = std::min(target_fps, static_cast<double>(stream->fps_cap));
        }
        const auto period = std::chrono::microseconds(static_cast<int64_t>(1'000'000.0 / target_fps));
        stream->next_frame_at = now + period;
        min_wait_ms = std::min(min_wait_ms, static_cast<int>(std::clamp<int64_t>(period.count() / 1000, 1, 50)));

        auto slot = stream->ring_pool.acquire_for_decode();
        if (!slot.has_value()) {
            continue;
        }

        const uint32_t stride = stream->decoder.width() * 4U;
        DecodedFrameMeta meta{};
        const auto decode_start = Clock::now();
        if (!stream->decoder.decode_next_xrgb(stream->shm_pool.slot_data(*slot), stride, meta)) {
            stream->ring_pool.cancel_decode(*slot);
            continue;
        }
        const auto decode_us = static_cast<uint32_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - decode_start).count());
        if (avg_decode_us_ <= 0.0) {
            avg_decode_us_ = static_cast<double>(decode_us);
        } else {
            avg_decode_us_ = avg_decode_us_ * 0.9 + static_cast<double>(decode_us) * 0.1;
        }
        if (decode_us > max_decode_us_) {
            max_decode_us_ = decode_us;
        }

        if (meta.pts_ns == stream->last_sent_pts_ns && stream->last_sent_pts_ns != 0) {
            stream->ring_pool.cancel_decode(*slot);
            continue;
        }
        stream->last_sent_pts_ns = meta.pts_ns;

        stream->ring_pool.mark_ready_queued(*slot, meta.pts_ns);
        if (auto ready = stream->ring_pool.acquire_ready_for_shell()) {
            if (send_shm_frame_ready(server, stream->connector, *ready, stream->ring_pool.generation(),
                                     stream->decoder.width(), stream->decoder.height(), stride,
                                     kDrmFormatXrgb8888, stream->shm_pool.slot_offset(*ready), meta.pts_ns)) {
                ++total_frames_rendered_;
                ++window_frames_;
                const auto after = Clock::now();
                const double elapsed = std::chrono::duration<double>(after - fps_window_start_).count();
                if (elapsed >= 1.0) {
                    measured_fps_x100_ = static_cast<uint32_t>((static_cast<double>(window_frames_) / elapsed) * 100.0);
                    window_frames_ = 0;
                    fps_window_start_ = after;
                    max_decode_us_ = decode_us;
                }
            }
        }
    }

    return min_wait_ms;
}

uint64_t OutputManager::total_dropped_frames() const {
    uint64_t total = 0;
    for (const auto& [_, stream] : streams_) {
        total += stream->ring_pool.dropped_frames();
    }
    return total;
}

std::string OutputManager::primary_backend() const {
    for (const auto& [_, stream] : streams_) {
        if (stream->decoder.is_open()) {
            return stream->decoder.active_backend();
        }
    }
    return "uninitialized";
}

PerfSnapshot OutputManager::perf_snapshot() const {
    PerfSnapshot snap{};
    snap.frames_rendered = total_frames_rendered_;
    snap.dropped_frames = total_dropped_frames();
    snap.avg_decode_us = static_cast<uint32_t>(avg_decode_us_);
    snap.max_decode_us = max_decode_us_;
    snap.decoder_backend = primary_backend();

    const double since_window =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - fps_window_start_).count();
    if (global_paused_ || since_window > 2.5) {
        snap.actual_fps_x100 = 0;
    } else if (measured_fps_x100_ > 0) {
        snap.actual_fps_x100 = measured_fps_x100_;
    } else if (since_window > 0.1 && window_frames_ > 0) {
        snap.actual_fps_x100 = static_cast<uint32_t>((static_cast<double>(window_frames_) / since_window) * 100.0);
    }

    for (const auto& [_, stream] : streams_) {
        if (!stream->decoder.is_open()) continue;
        ++snap.active_streams;
        snap.shm_pool_kb += stream->shm_pool.total_size() / 1024U;
        if (snap.width == 0) {
            snap.width = stream->decoder.width();
            snap.height = stream->decoder.height();
            double target = stream->decoder.nominal_fps() > 1.0 ? stream->decoder.nominal_fps() : 30.0;
            if (stream->fps_cap > 0) {
                target = std::min(target, static_cast<double>(stream->fps_cap));
            }
            snap.target_fps_x100 = static_cast<uint32_t>(target * 100.0);
        }
    }
    return snap;
}

}  // namespace vellum
