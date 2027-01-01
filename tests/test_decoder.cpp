extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
}

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

#include "daemon/codec/decoder.hpp"

#define CHECK(cond)                                                                        \
    do {                                                                                   \
        if (!(cond)) {                                                                     \
            std::cerr << "CHECK failed at line " << __LINE__ << ": " << #cond << "\n";     \
            std::exit(1);                                                                  \
        }                                                                                  \
    } while (0)

namespace {

void generate_test_mkv(const std::filesystem::path& path, int width, int height, int frame_count) {
    AVFormatContext* fmt = nullptr;
    CHECK(avformat_alloc_output_context2(&fmt, nullptr, "matroska", path.c_str()) >= 0);

    const AVCodec* enc = avcodec_find_encoder(AV_CODEC_ID_FFV1);
    CHECK(enc != nullptr);

    AVStream* st = avformat_new_stream(fmt, enc);
    CHECK(st != nullptr);
    st->time_base = AVRational{1, 30};

    AVCodecContext* ctx = avcodec_alloc_context3(enc);
    CHECK(ctx != nullptr);
    ctx->width = width;
    ctx->height = height;
    ctx->time_base = st->time_base;
    ctx->framerate = AVRational{30, 1};
    ctx->pix_fmt = AV_PIX_FMT_YUV420P;
    ctx->gop_size = 1;
    CHECK(avcodec_open2(ctx, enc, nullptr) >= 0);
    CHECK(avcodec_parameters_from_context(st->codecpar, ctx) >= 0);

    CHECK(avio_open(&fmt->pb, path.c_str(), AVIO_FLAG_WRITE) >= 0);
    CHECK(avformat_write_header(fmt, nullptr) >= 0);

    AVFrame* frame = av_frame_alloc();
    AVPacket* pkt = av_packet_alloc();
    CHECK(frame && pkt);
    frame->format = ctx->pix_fmt;
    frame->width = width;
    frame->height = height;
    CHECK(av_frame_get_buffer(frame, 0) >= 0);

    auto drain = [&]() {
        while (avcodec_receive_packet(ctx, pkt) == 0) {
            av_packet_rescale_ts(pkt, ctx->time_base, st->time_base);
            pkt->stream_index = st->index;
            CHECK(av_interleaved_write_frame(fmt, pkt) >= 0);
            av_packet_unref(pkt);
        }
    };

    for (int i = 0; i < frame_count; ++i) {
        CHECK(av_frame_make_writable(frame) >= 0);
        // Distinct luma value per frame (non-black) so decoded XRGB8888 is visibly non-zero.
        const uint8_t y_val = static_cast<uint8_t>(60 + i * 25);
        for (int y = 0; y < height; ++y) {
            std::memset(frame->data[0] + y * frame->linesize[0], y_val, static_cast<size_t>(width));
        }
        for (int y = 0; y < height / 2; ++y) {
            std::memset(frame->data[1] + y * frame->linesize[1], 128, static_cast<size_t>(width / 2));
            std::memset(frame->data[2] + y * frame->linesize[2], 128, static_cast<size_t>(width / 2));
        }
        frame->pts = i;
        CHECK(avcodec_send_frame(ctx, frame) >= 0);
        drain();
    }

    CHECK(avcodec_send_frame(ctx, nullptr) >= 0);
    drain();
    CHECK(av_write_trailer(fmt) >= 0);

    av_packet_free(&pkt);
    av_frame_free(&frame);
    avcodec_free_context(&ctx);
    avio_closep(&fmt->pb);
    avformat_free_context(fmt);
}

}  // namespace

int main() {
    const std::filesystem::path video_path = "/tmp/vellum-test-loop.mkv";
    generate_test_mkv(video_path, 64, 64, 5);

    vellum::Decoder dec;
    std::string err;

    // Non-existent file must be rejected cleanly.
    CHECK(!dec.open("/tmp/does-not-exist-vellum.mp4", "auto", 2, err));

    // Open generated local MKV and decode across multiple seamless loops.
    CHECK(dec.open(video_path, "auto", 2, err));
    CHECK(dec.is_open());
    CHECK(dec.width() == 64 && dec.height() == 64);

    const uint32_t stride = dec.width() * 4U;
    std::vector<uint8_t> xrgb(stride * dec.height(), 0);

    uint64_t prev_pts = 0;
    uint32_t loop_events = 0;
    for (int i = 0; i < 16; ++i) {
        vellum::DecodedFrameMeta meta{};
        CHECK(dec.decode_next_xrgb(xrgb.data(), stride, meta));
        CHECK(meta.width == 64 && meta.height == 64);
        if (i > 0) {
            CHECK(meta.pts_ns > prev_pts);
        }
        prev_pts = meta.pts_ns;
        if (meta.eof_looped) {
            ++loop_events;
        }
        // Verify normalized XRGB8888 output is non-zero.
        CHECK(xrgb[0] > 0 || xrgb[1] > 0 || xrgb[2] > 0);
    }

    CHECK(loop_events >= 2);
    CHECK(dec.loop_count() >= 2);

    dec.close();
    std::filesystem::remove(video_path);
    std::cout << "test_decoder: all assertions passed (backend=" << dec.active_backend()
              << ", loops=" << loop_events << ")\n";
    return 0;
}
