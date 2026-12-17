// FFmpeg headers and small owners for its objects.
#pragma once

#include "base.h"

#include <d3d11_4.h>   // must come before FFmpeg, which would include it as C

#pragma warning(push, 0)
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}
#pragma warning(pop)

#include <memory>

inline int checkAv(int code, const char* what) {
    if (code >= 0) return code;
    char text[AV_ERROR_MAX_STRING_SIZE]{};
    av_strerror(code, text, sizeof text);
    throw std::runtime_error(std::string(what) + ": " + text);
}

struct AvDelete {
    void operator()(AVPacket* p) const { av_packet_free(&p); }
    void operator()(AVFrame* p) const { av_frame_free(&p); }
    void operator()(AVCodecContext* p) const { avcodec_free_context(&p); }
    void operator()(AVCodecParameters* p) const { avcodec_parameters_free(&p); }
    void operator()(AVBufferRef* p) const { av_buffer_unref(&p); }
};
using Packet = std::unique_ptr<AVPacket, AvDelete>;
using Frame = std::unique_ptr<AVFrame, AvDelete>;
using Codec = std::unique_ptr<AVCodecContext, AvDelete>;
using BufferRef = std::unique_ptr<AVBufferRef, AvDelete>;
using Params = std::shared_ptr<AVCodecParameters>;
