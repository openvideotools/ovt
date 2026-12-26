// SPDX-FileCopyrightText: 2026 The Open Video Tools contributors
// SPDX-License-Identifier: LGPL-2.1-or-later
//
// ovt_plugin_ffmpeg_framemd5 <file.264> [h264|hevc]: `ffmpeg -i <file> -f framemd5 -` in-tree (WI-2.169 AT1 oracle,
// so CI needs no ffmpeg executable; WI-2.171 AT1 adds the hevc codec argument, default h264). Parser + software
// decoder of the named codec, default cropping; prints "<packet index> <md5>" per output
// frame in output order, where the packet index (in pts) is the access unit that started the frame and the MD5 is
// over the cropped picture packed with alignment 1, as framemd5 hashes rawvideo. Exit 0 on success, 1 on error.

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/imgutils.h>
#include <libavutil/md5.h>
}

#include <array>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <vector>

namespace {

// Prints every frame the decoder has ready; false on a decoder error.
bool print_frames(AVCodecContext* ctx, AVFrame* frame) {
  constexpr std::array<char, 17> kHex = {"0123456789abcdef"};
  for (;;) {
    const int err = avcodec_receive_frame(ctx, frame);
    if (err == AVERROR(EAGAIN) || err == AVERROR_EOF) {
      return true;
    }
    const auto fmt = static_cast<AVPixelFormat>(frame->format);
    const int size = err < 0 ? err : av_image_get_buffer_size(fmt, frame->width, frame->height, 1);
    if (size < 0) {
      return false;
    }
    std::vector<uint8_t> buf(static_cast<size_t>(size));
    av_image_copy_to_buffer(buf.data(), size, frame->data,  // NOLINT(*-array-to-pointer-decay): FFmpeg API
                            frame->linesize, fmt, frame->width, frame->height, 1);  // NOLINT(*-array-to-pointer-decay)
    std::array<uint8_t, 16> md5{};
    av_md5_sum(md5.data(), buf.data(), buf.size());
    std::cout << frame->pts << ' ';
    for (const uint8_t b : md5) {
      std::cout << kHex.at(b >> 4) << kHex.at(b & 15U);
    }
    std::cout << '\n';
    av_frame_unref(frame);
  }
}

// Sends one packet, reading frames out first when the decoder asks for it; decode errors are ignored, as ffmpeg does.
bool decode(AVCodecContext* ctx, const AVPacket* pkt, AVFrame* frame) {
  if (avcodec_send_packet(ctx, pkt) == AVERROR(EAGAIN)) {
    if (!print_frames(ctx, frame)) {
      return false;
    }
    avcodec_send_packet(ctx, pkt);
  }
  return print_frames(ctx, frame);
}

bool run(std::vector<uint8_t>& bytes, size_t data_size, AVCodecID codec_id) {
  const AVCodec* codec = avcodec_find_decoder(codec_id);
  AVCodecParserContext* parser = av_parser_init(codec_id);
  AVCodecContext* ctx = codec != nullptr ? avcodec_alloc_context3(codec) : nullptr;
  AVPacket* pkt = av_packet_alloc();
  AVFrame* frame = av_frame_alloc();
  if (ctx != nullptr) {
    // Exact cropping, as `ffmpeg -f framemd5` crops (fftools, FFmpeg 7.1+): without this flag libavcodec rounds an
    // unaligned crop_left down to the plane alignment and keeps the columns (CONFWIN-style conformance windows).
    ctx->flags |= AV_CODEC_FLAG_UNALIGNED;
    if (codec_id == AV_CODEC_ID_H264) {
      // #1521: without a VUI bitstream_restriction libavcodec starts at a reorder depth of 0 and drops the pictures
      // that arrive out of order. Strict compliance takes the depth from the level's DPB size, as the playback and
      // analysis decoders and the decode_md5 reference (md5_support.cpp) do; conformance decoders output every
      // picture (H.264 C.4.5.3).
      ctx->strict_std_compliance = FF_COMPLIANCE_STRICT;
    }
  }
  bool ok = parser != nullptr && ctx != nullptr && pkt != nullptr && frame != nullptr &&
            avcodec_open2(ctx, codec, nullptr) >= 0;
  int64_t index = 0;
  size_t pos = 0;
  bool eof = false;
  while (ok && !eof) {
    uint8_t* out = nullptr;
    int out_size = 0;
    const size_t remaining = data_size - pos;
    eof = remaining == 0;  // a zero-length call makes the parser return its last access unit
    pos += static_cast<size_t>(av_parser_parse2(parser, ctx, &out, &out_size, eof ? nullptr : &bytes.at(pos),
                                                static_cast<int>(remaining), AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0));
    if (out_size > 0) {
      pkt->data = out;
      pkt->size = out_size;
      pkt->pts = index++;
      ok = decode(ctx, pkt, frame);
    }
  }
  ok = ok && decode(ctx, nullptr, frame);
  av_frame_free(&frame);
  av_packet_free(&pkt);
  avcodec_free_context(&ctx);
  av_parser_close(parser);
  return ok;
}

}  // namespace

int main(int argc, char** argv) {
  try {
    const std::vector<const char*> args(argv, argv + argc);  // NOLINT(*-pointer-arithmetic)
    std::ifstream in(args.size() >= 2 ? args[1] : "", std::ios::binary);
    const std::string codec_name = args.size() == 3 ? args[2] : "h264";
    const AVCodecID codec_id = codec_name == "hevc" ? AV_CODEC_ID_HEVC : AV_CODEC_ID_H264;
    if (args.size() < 2 || args.size() > 3 || !in || (codec_name != "h264" && codec_name != "hevc")) {
      std::cerr << "usage: ovt_plugin_ffmpeg_framemd5 <readable Annex B file> [h264|hevc]\n";
      return 1;
    }
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const size_t data_size = bytes.size();
    bytes.resize(data_size + AV_INPUT_BUFFER_PADDING_SIZE, 0);
    return run(bytes, data_size, codec_id) ? 0 : 1;
  } catch (...) {
    return 1;  // out of memory or a stream error: no exception leaves main
  }
}
