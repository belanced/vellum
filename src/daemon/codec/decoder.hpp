#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

struct AVBufferRef;
struct AVCodecContext;
struct AVFormatContext;
struct AVFrame;
struct AVPacket;
struct SwsContext;

namespace vellum {

struct DecodedFrameMeta {
    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t pts_ns = 0;
    bool eof_looped = false;
};

class Decoder {
public:
    Decoder() = default;
    ~Decoder();

    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;

    bool open(const std::filesystem::path& media_path,
              const std::string& preferred_backend,
              uint32_t software_threads,
              std::string& error_out);
    void close();

    const std::string& active_backend() const { return active_backend_; }
    bool is_open() const { return is_open_; }
    uint32_t width() const { return width_; }
    uint32_t height() const { return height_; }
    double nominal_fps() const { return nominal_fps_; }
    uint64_t loop_count() const { return loop_count_; }

    // Decodes the next video frame and writes normalized XRGB8888 (BGR0) pixels
    // directly into dst (if non-null) with row stride dst_stride.
    // Audio streams are ignored; EOF triggers keyframe-aligned seamless looping.
    bool decode_next_xrgb(uint8_t* dst, uint32_t dst_stride, DecodedFrameMeta& out_meta);

private:
    bool init_hw_device(const std::string& preferred_backend);
    bool seek_to_start();

    bool is_open_ = false;
    std::string active_backend_ = "uninitialized";
    std::filesystem::path media_path_;
    uint32_t software_threads_ = 2;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    double nominal_fps_ = 30.0;
    int video_stream_index_ = -1;
    int hw_pix_fmt_ = -1;

    uint64_t loop_count_ = 0;
    uint64_t pts_offset_ns_ = 0;
    uint64_t last_frame_pts_ns_ = 0;
    uint64_t frame_duration_ns_ = 33'333'333ULL;

    AVFormatContext* fmt_ctx_ = nullptr;
    AVCodecContext* codec_ctx_ = nullptr;
    AVBufferRef* hw_device_ctx_ = nullptr;
    AVPacket* packet_ = nullptr;
    AVFrame* frame_ = nullptr;
    AVFrame* sw_frame_ = nullptr;
    SwsContext* sws_ctx_ = nullptr;
    int sws_src_fmt_ = -1;
};

}  // namespace vellum
