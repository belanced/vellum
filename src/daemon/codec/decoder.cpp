#include "daemon/codec/decoder.hpp"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixdesc.h>
#include <libswscale/swscale.h>
}

#include <algorithm>
#include <vector>

#include "daemon/io/local_file.hpp"

namespace vellum {

namespace {

enum AVPixelFormat select_hw_pix_fmt(AVCodecContext* ctx, const enum AVPixelFormat* pix_fmts) {
    const int target = *static_cast<const int*>(ctx->opaque);
    for (const enum AVPixelFormat* p = pix_fmts; *p != AV_PIX_FMT_NONE; ++p) {
        if (*p == static_cast<enum AVPixelFormat>(target)) {
            return *p;
        }
    }
    return pix_fmts[0];
}

std::string av_err_str(int errnum) {
    char buf[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(errnum, buf, sizeof(buf));
    return std::string(buf);
}

struct HwCandidate {
    AVHWDeviceType type;
    const char* name;
    const char* device;
};

std::vector<HwCandidate> build_hw_candidates(const std::string& preferred) {
    if (preferred == "software") {
        return {};
    }
    if (preferred == "nvdec" || preferred == "cuda") {
        return {{AV_HWDEVICE_TYPE_CUDA, "nvdec", nullptr}};
    }
    if (preferred == "vaapi") {
        return {{AV_HWDEVICE_TYPE_VAAPI, "vaapi", "/dev/dri/renderD128"}};
    }
    if (preferred == "vulkan") {
        return {{AV_HWDEVICE_TYPE_VULKAN, "vulkan", nullptr}};
    }
    return {
        {AV_HWDEVICE_TYPE_CUDA, "nvdec", nullptr},
        {AV_HWDEVICE_TYPE_VAAPI, "vaapi", "/dev/dri/renderD128"},
        {AV_HWDEVICE_TYPE_VULKAN, "vulkan", nullptr},
    };
}

}  // namespace

Decoder::~Decoder() {
    close();
}

bool Decoder::init_hw_device(const std::string& preferred_backend) {
    const auto candidates = build_hw_candidates(preferred_backend);
    const AVCodec* codec = codec_ctx_->codec;

    for (const auto& cand : candidates) {
        AVPixelFormat matched_fmt = AV_PIX_FMT_NONE;
        for (int i = 0;; ++i) {
            const AVCodecHWConfig* cfg = avcodec_get_hw_config(codec, i);
            if (!cfg) break;
            if ((cfg->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) &&
                cfg->device_type == cand.type) {
                matched_fmt = cfg->pix_fmt;
                break;
            }
        }
        if (matched_fmt == AV_PIX_FMT_NONE) {
            continue;
        }

        AVBufferRef* dev_ctx = nullptr;
        if (av_hwdevice_ctx_create(&dev_ctx, cand.type, cand.device, nullptr, 0) == 0) {
            hw_device_ctx_ = dev_ctx;
            hw_pix_fmt_ = static_cast<int>(matched_fmt);
            codec_ctx_->hw_device_ctx = av_buffer_ref(hw_device_ctx_);
            codec_ctx_->opaque = &hw_pix_fmt_;
            codec_ctx_->get_format = select_hw_pix_fmt;
            active_backend_ = cand.name;
            return true;
        }
    }

    active_backend_ = "software";
    return false;
}

bool Decoder::open(const std::filesystem::path& media_path,
                   const std::string& preferred_backend,
                   uint32_t software_threads,
                   std::string& error_out) {
    close();

    const auto check = validate_local_media_file(media_path);
    if (!check.ok) {
        error_out = check.reason;
        return false;
    }

    int rc = avformat_open_input(&fmt_ctx_, media_path.c_str(), nullptr, nullptr);
    if (rc < 0) {
        error_out = "avformat_open_input failed: " + av_err_str(rc);
        close();
        return false;
    }

    rc = avformat_find_stream_info(fmt_ctx_, nullptr);
    if (rc < 0) {
        error_out = "avformat_find_stream_info failed: " + av_err_str(rc);
        close();
        return false;
    }

    const AVCodec* decoder = nullptr;
    video_stream_index_ = av_find_best_stream(fmt_ctx_, AVMEDIA_TYPE_VIDEO, -1, -1, &decoder, 0);
    if (video_stream_index_ < 0 || !decoder) {
        error_out = "no supported video stream found";
        close();
        return false;
    }

    // Ignore all non-video streams (audio/subtitles/attachments).
    for (unsigned int i = 0; i < fmt_ctx_->nb_streams; ++i) {
        if (static_cast<int>(i) != video_stream_index_) {
            fmt_ctx_->streams[i]->discard = AVDISCARD_ALL;
        }
    }

    codec_ctx_ = avcodec_alloc_context3(decoder);
    if (!codec_ctx_) {
        error_out = "avcodec_alloc_context3 failed";
        close();
        return false;
    }

    AVStream* stream = fmt_ctx_->streams[video_stream_index_];
    rc = avcodec_parameters_to_context(codec_ctx_, stream->codecpar);
    if (rc < 0) {
        error_out = "avcodec_parameters_to_context failed: " + av_err_str(rc);
        close();
        return false;
    }

    software_threads_ = std::max(1U, software_threads);
    codec_ctx_->thread_count = static_cast<int>(software_threads_);

    init_hw_device(preferred_backend);

    rc = avcodec_open2(codec_ctx_, decoder, nullptr);
    if (rc < 0 && hw_device_ctx_ != nullptr) {
        // Fallback to bounded software decode if HW codec open fails.
        av_buffer_unref(&codec_ctx_->hw_device_ctx);
        av_buffer_unref(&hw_device_ctx_);
        codec_ctx_->get_format = nullptr;
        codec_ctx_->opaque = nullptr;
        hw_pix_fmt_ = -1;
        active_backend_ = "software";
        rc = avcodec_open2(codec_ctx_, decoder, nullptr);
    }
    if (rc < 0) {
        error_out = "avcodec_open2 failed: " + av_err_str(rc);
        close();
        return false;
    }

    packet_ = av_packet_alloc();
    frame_ = av_frame_alloc();
    sw_frame_ = av_frame_alloc();
    if (!packet_ || !frame_ || !sw_frame_) {
        error_out = "failed to allocate FFmpeg packet/frames";
        close();
        return false;
    }

    width_ = static_cast<uint32_t>(codec_ctx_->width);
    height_ = static_cast<uint32_t>(codec_ctx_->height);
    const AVRational fr = av_guess_frame_rate(fmt_ctx_, stream, nullptr);
    if (fr.num > 0 && fr.den > 0) {
        nominal_fps_ = av_q2d(fr);
        if (nominal_fps_ > 1.0 && nominal_fps_ <= 240.0) {
            frame_duration_ns_ = static_cast<uint64_t>(1'000'000'000.0 / nominal_fps_);
        }
    }

    media_path_ = media_path;
    loop_count_ = 0;
    pts_offset_ns_ = 0;
    last_frame_pts_ns_ = 0;
    is_open_ = true;
    return true;
}

void Decoder::close() {
    if (sws_ctx_) {
        sws_freeContext(sws_ctx_);
        sws_ctx_ = nullptr;
    }
    sws_src_fmt_ = -1;
    if (sw_frame_) av_frame_free(&sw_frame_);
    if (frame_) av_frame_free(&frame_);
    if (packet_) av_packet_free(&packet_);
    if (codec_ctx_) avcodec_free_context(&codec_ctx_);
    if (hw_device_ctx_) av_buffer_unref(&hw_device_ctx_);
    if (fmt_ctx_) avformat_close_input(&fmt_ctx_);

    video_stream_index_ = -1;
    hw_pix_fmt_ = -1;
    width_ = 0;
    height_ = 0;
    is_open_ = false;
}

bool Decoder::seek_to_start() {
    if (!fmt_ctx_ || !codec_ctx_) return false;
    if (av_seek_frame(fmt_ctx_, video_stream_index_, 0, AVSEEK_FLAG_BACKWARD) < 0) {
        return false;
    }
    avcodec_flush_buffers(codec_ctx_);
    ++loop_count_;
    pts_offset_ns_ = last_frame_pts_ns_ + frame_duration_ns_;
    return true;
}

bool Decoder::decode_next_xrgb(uint8_t* dst, uint32_t dst_stride, DecodedFrameMeta& out_meta) {
    if (!is_open_) return false;

    bool looped = false;
    for (int attempts = 0; attempts < 512; ++attempts) {
        int rc = avcodec_receive_frame(codec_ctx_, frame_);
        if (rc == 0) {
            AVFrame* src = frame_;
            if (hw_pix_fmt_ >= 0 && frame_->format == hw_pix_fmt_) {
                av_frame_unref(sw_frame_);
                if (av_hwframe_transfer_data(sw_frame_, frame_, 0) < 0) {
                    av_frame_unref(frame_);
                    return false;
                }
                src = sw_frame_;
            }

            if (dst != nullptr && dst_stride >= width_ * 4U) {
                if (!sws_ctx_ || sws_src_fmt_ != src->format) {
                    if (sws_ctx_) sws_freeContext(sws_ctx_);
                    sws_ctx_ = sws_getContext(
                        src->width, src->height, static_cast<AVPixelFormat>(src->format),
                        static_cast<int>(width_), static_cast<int>(height_), AV_PIX_FMT_BGR0,
                        SWS_BILINEAR, nullptr, nullptr, nullptr);
                    sws_src_fmt_ = src->format;
                }
                if (!sws_ctx_) {
                    av_frame_unref(frame_);
                    return false;
                }
                uint8_t* dst_planes[4] = {dst, nullptr, nullptr, nullptr};
                int dst_linesizes[4] = {static_cast<int>(dst_stride), 0, 0, 0};
                sws_scale(sws_ctx_, src->data, src->linesize, 0, src->height, dst_planes, dst_linesizes);
            }

            uint64_t rel_pts_ns = 0;
            if (frame_->best_effort_timestamp != AV_NOPTS_VALUE) {
                const AVRational tb = fmt_ctx_->streams[video_stream_index_]->time_base;
                const double sec = static_cast<double>(frame_->best_effort_timestamp) * av_q2d(tb);
                if (sec > 0.0) {
                    rel_pts_ns = static_cast<uint64_t>(sec * 1'000'000'000.0);
                }
            } else {
                rel_pts_ns = last_frame_pts_ns_ >= pts_offset_ns_
                                 ? (last_frame_pts_ns_ - pts_offset_ns_) + frame_duration_ns_
                                 : 0;
            }

            uint64_t mono_pts = pts_offset_ns_ + rel_pts_ns;
            if (mono_pts <= last_frame_pts_ns_ && last_frame_pts_ns_ > 0) {
                mono_pts = last_frame_pts_ns_ + frame_duration_ns_;
            }
            last_frame_pts_ns_ = mono_pts;

            out_meta.width = width_;
            out_meta.height = height_;
            out_meta.pts_ns = mono_pts;
            out_meta.eof_looped = looped;

            av_frame_unref(frame_);
            return true;
        }

        if (rc == AVERROR_EOF) {
            if (!seek_to_start()) {
                return false;
            }
            looped = true;
            continue;
        }

        if (rc != AVERROR(EAGAIN)) {
            return false;
        }

        // Feed next video packet to decoder.
        int read_rc = av_read_frame(fmt_ctx_, packet_);
        if (read_rc == AVERROR_EOF) {
            avcodec_send_packet(codec_ctx_, nullptr);
            continue;
        }
        if (read_rc < 0) {
            return false;
        }
        if (packet_->stream_index == video_stream_index_) {
            avcodec_send_packet(codec_ctx_, packet_);
        }
        av_packet_unref(packet_);
    }

    return false;
}

}  // namespace vellum
