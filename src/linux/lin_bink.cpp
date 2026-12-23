#include "compat.h"
#include "lin_local.h"

#include <SDL3/SDL.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <string>
#include <vector>
#include <algorithm>

void Com_Printf(int channel, const char *fmt, ...);
// one-time trace of the movie path (Android showed green movies: where does it stop?)
static int g_binkTrace = 6;
#define BINK_TRACE(...) do { if (g_binkTrace > 0) { --g_binkTrace; Com_Printf(16, __VA_ARGS__); } } while (0)

extern "C" {
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
#include <libavutil/channel_layout.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>
}

extern std::string Lin_ResolveCaseInsensitivePath(const char* rawPath);

struct BINKPLANE {
    int32_t  Allocate;
    void*    Buffer;
    uint32_t BufferPitch;
};

struct BINKFRAMEPLANESET {
    BINKPLANE YPlane;
    BINKPLANE cRPlane;
    BINKPLANE cBPlane;
    BINKPLANE APlane;
};

static constexpr int kBinkMaxFrameBuffers = 2;

struct BINKFRAMEBUFFERS {
    int32_t           TotalFrames;
    uint32_t          YABufferWidth;
    uint32_t          YABufferHeight;
    uint32_t          cRcBBufferWidth;
    uint32_t          cRcBBufferHeight;
    uint32_t          FrameNum;
    BINKFRAMEPLANESET Frames[kBinkMaxFrameBuffers];
};

struct BINK_FFMPEG {
    uint32_t Width;
    uint32_t Height;
    uint32_t Frames;
    uint32_t FrameNum;
    uint32_t LastFrameNum;
    uint32_t FrameRate;
    uint32_t FrameRateDiv;
    uint32_t ReadError;
    uint32_t OpenFlags;
    uint32_t BinkType;
    uint32_t Size;
    uint32_t FrameSize;
    uint32_t SndSize;

    AVFormatContext* fmtCtx       = nullptr;
    AVCodecContext*  vidCtx       = nullptr;
    AVCodecContext*  audCtx       = nullptr;
    SwsContext*      swsCtx       = nullptr;
    SwrContext*      swrCtx       = nullptr;
    AVPacket*        pkt          = nullptr;
    AVFrame*         vidFrame     = nullptr;
    AVFrame*         audFrame     = nullptr;
    int              vidStreamIdx = -1;
    int              audStreamIdx = -1;

    SDL_AudioStream* audStream    = nullptr;
    bool             soundEnabled = true;
    bool             paused       = false;
    bool             hasFrame     = false;
    bool             eof          = false;

    uint64_t         nextFrameNs  = 0;
    uint64_t         frameDurNs   = 33333333ULL;

    bool             hasRegisteredFB = false;
    // the game's own frame-buffer set, as real Bink keeps it: the game sets the plane pointers in it before each
    // BinkDoFrame (a copy taken at registration held no pointers, so decoded frames went nowhere: green movies)
    BINKFRAMEBUFFERS* registeredFB = nullptr;

    // BINKFROMMEMORY: the movie is a rawfile in a fastfile; FFmpeg reads it through a custom AVIOContext
    AVIOContext*     memIo        = nullptr;
    const uint8_t*   memData      = nullptr;
    int64_t          memSize      = 0;
    int64_t          memPos       = 0;
};

static int MemRead(void* opaque, uint8_t* buf, int size) {
    auto* b = static_cast<BINK_FFMPEG*>(opaque);
    const int64_t left = b->memSize - b->memPos;
    if (left <= 0) return AVERROR_EOF;
    const int n = (int)std::min<int64_t>(left, size);
    memcpy(buf, b->memData + b->memPos, n);
    b->memPos += n;
    return n;
}

static int64_t MemSeek(void* opaque, int64_t offset, int whence) {
    auto* b = static_cast<BINK_FFMPEG*>(opaque);
    if (whence & AVSEEK_SIZE) return b->memSize;
    int64_t base = 0;
    switch (whence & 3) {
        case SEEK_SET: base = 0; break;
        case SEEK_CUR: base = b->memPos; break;
        case SEEK_END: base = b->memSize; break;
        default: return -1;
    }
    const int64_t p = base + offset;
    if (p < 0 || p > b->memSize) return -1;
    b->memPos = p;
    return p;
}

static thread_local char g_binkLastError[256] = "";

static void SetBinkError(const char* msg) {
    snprintf(g_binkLastError, sizeof(g_binkLastError), "%s", msg ? msg : "");
}

static void CopyPlane(uint8_t* dst, uint32_t dstPitch,
                      const uint8_t* src, int srcPitch,
                      uint32_t width, uint32_t height) {
    if (!dst || !src) return;
    uint32_t copyBytes = std::min<uint32_t>(width, dstPitch);
    for (uint32_t y = 0; y < height; ++y) {
        memcpy(dst + y * dstPitch, src + y * srcPitch, copyBytes);
    }
}

static void UploadToRegisteredFrameBuffers(BINK_FFMPEG* b) {
    if (!b->hasRegisteredFB || !b->hasFrame) return;

    int slot = b->registeredFB->FrameNum % std::max(1, b->registeredFB->TotalFrames);
    BINKFRAMEPLANESET& dst = b->registeredFB->Frames[slot];

    uint32_t w  = b->Width;
    uint32_t h  = b->Height;
    uint32_t cw = (w + 1) / 2;
    uint32_t ch = (h + 1) / 2;

    CopyPlane(static_cast<uint8_t*>(dst.YPlane.Buffer), dst.YPlane.BufferPitch,
              b->vidFrame->data[0], b->vidFrame->linesize[0], w, h);
    CopyPlane(static_cast<uint8_t*>(dst.cRPlane.Buffer), dst.cRPlane.BufferPitch,
              b->vidFrame->data[2], b->vidFrame->linesize[2], cw, ch);
    CopyPlane(static_cast<uint8_t*>(dst.cBPlane.Buffer), dst.cBPlane.BufferPitch,
              b->vidFrame->data[1], b->vidFrame->linesize[1], cw, ch);

    if (dst.APlane.Buffer && b->vidFrame->format == AV_PIX_FMT_YUVA420P && b->vidFrame->data[3]) {
        CopyPlane(static_cast<uint8_t*>(dst.APlane.Buffer), dst.APlane.BufferPitch,
                  b->vidFrame->data[3], b->vidFrame->linesize[3], w, h);
    }
}

static void PushDecodedAudio(BINK_FFMPEG* b) {
    if (!b->audStream || !b->swrCtx || !b->soundEnabled) return;

    int outSamples = av_rescale_rnd(
        swr_get_delay(b->swrCtx, b->audCtx->sample_rate) + b->audFrame->nb_samples,
        48000, b->audCtx->sample_rate, AV_ROUND_UP);

    std::vector<float> pcm(static_cast<size_t>(outSamples) * 2);
    uint8_t* outPtrs[1] = { reinterpret_cast<uint8_t*>(pcm.data()) };

    int converted = swr_convert(
        b->swrCtx, outPtrs, outSamples,
        const_cast<const uint8_t**>(b->audFrame->extended_data),
        b->audFrame->nb_samples);

    if (converted > 0) {
        SDL_PutAudioStreamData(b->audStream, pcm.data(),
                               converted * 2 * static_cast<int>(sizeof(float)));
    }
}

static bool DecodeNextVideoFrame(BINK_FFMPEG* b) {
    if (!b || !b->fmtCtx || !b->vidCtx) return false;

    if (avcodec_receive_frame(b->vidCtx, b->vidFrame) == 0) {
        b->hasFrame = true;
        return true;
    }

    while (av_read_frame(b->fmtCtx, b->pkt) >= 0) {
        if (b->pkt->stream_index == b->audStreamIdx && b->audCtx) {
            if (avcodec_send_packet(b->audCtx, b->pkt) == 0) {
                while (avcodec_receive_frame(b->audCtx, b->audFrame) == 0) {
                    PushDecodedAudio(b);
                }
            }
            av_packet_unref(b->pkt);
            continue;
        }

        if (b->pkt->stream_index == b->vidStreamIdx) {
            int ret = avcodec_send_packet(b->vidCtx, b->pkt);
            av_packet_unref(b->pkt);
            if (ret < 0) continue;

            if (avcodec_receive_frame(b->vidCtx, b->vidFrame) == 0) {
                b->hasFrame = true;
                return true;
            }
        } else {
            av_packet_unref(b->pkt);
        }
    }

    b->eof = true;
    return false;
}

extern "C" {

typedef BINK_FFMPEG* HBINK;

void BinkClose(HBINK b) {
    if (!b) return;
    if (b->audStream) {
        SDL_PauseAudioStreamDevice(b->audStream);
        SDL_DestroyAudioStream(b->audStream);
    }
    sws_freeContext(b->swsCtx);
    swr_free(&b->swrCtx);
    av_frame_free(&b->vidFrame);
    av_frame_free(&b->audFrame);
    av_packet_free(&b->pkt);
    avcodec_free_context(&b->vidCtx);
    avcodec_free_context(&b->audCtx);
    avformat_close_input(&b->fmtCtx);
    if (b->memIo) {
        av_freep(&b->memIo->buffer);
        avio_context_free(&b->memIo);
    }
    delete b;
}

HBINK BinkOpen(const char* name, uint32_t flags) {
    g_binkLastError[0] = '\0';
    if (!name) return nullptr;
    auto* b = new BINK_FFMPEG{};
    b->OpenFlags = flags;
    std::string resolved;
    if (flags & 0x04000000u) {
        // BINKFROMMEMORY: 'name' is the movie data; the Bink header's second word is the file size minus 8
        const auto* data = reinterpret_cast<const uint8_t*>(name);
        uint32_t sizeMinus8 = 0;
        memcpy(&sizeMinus8, data + 4, 4);
        b->memData = data;
        b->memSize = (int64_t)sizeMinus8 + 8;
        const int kIo = 64 * 1024;
        auto* ioBuf = static_cast<uint8_t*>(av_malloc(kIo));
        b->memIo = avio_alloc_context(ioBuf, kIo, 0, b, MemRead, nullptr, MemSeek);
        b->fmtCtx = avformat_alloc_context();
        if (!b->memIo || !b->fmtCtx) {
            SetBinkError("BINKFROMMEMORY: out of memory");
            BinkClose(b);
            return nullptr;
        }
        b->fmtCtx->pb = b->memIo;
        b->fmtCtx->flags |= AVFMT_FLAG_CUSTOM_IO;
    } else {
        if (!*name) { delete b; return nullptr; }
        resolved = Lin_ResolveCaseInsensitivePath(name);
    }

    if (avformat_open_input(&b->fmtCtx, (flags & 0x04000000u) ? nullptr : resolved.c_str(), nullptr, nullptr) < 0) {
        SetBinkError("avformat_open_input failed");
        BinkClose(b);
        return nullptr;
    }

    if (avformat_find_stream_info(b->fmtCtx, nullptr) < 0) {
        SetBinkError("avformat_find_stream_info failed");
        BinkClose(b);
        return nullptr;
    }

    b->vidStreamIdx = av_find_best_stream(b->fmtCtx, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (b->vidStreamIdx < 0) {
        SetBinkError("No video stream in Bink file");
        BinkClose(b);
        return nullptr;
    }

    AVStream* vStream = b->fmtCtx->streams[b->vidStreamIdx];
    const AVCodec* vCodec = avcodec_find_decoder(vStream->codecpar->codec_id);
    if (!vCodec) {
        SetBinkError("Bink video decoder not found in libavcodec");
        BinkClose(b);
        return nullptr;
    }

    b->vidCtx = avcodec_alloc_context3(vCodec);
    avcodec_parameters_to_context(b->vidCtx, vStream->codecpar);
    if (avcodec_open2(b->vidCtx, vCodec, nullptr) < 0) {
        SetBinkError("avcodec_open2 (video) failed");
        BinkClose(b);
        return nullptr;
    }

    b->Width        = static_cast<uint32_t>(b->vidCtx->width);
    b->Height       = static_cast<uint32_t>(b->vidCtx->height);
    // the frame count: FFmpeg's Bink demuxer gives it as the stream's duration (in frames), not nb_frames. With 1
    // every movie went back to its start after each frame
    b->Frames       = (vStream->nb_frames > 0) ? static_cast<uint32_t>(vStream->nb_frames)
                    : (vStream->duration > 0) ? static_cast<uint32_t>(vStream->duration) : 1;
    b->FrameNum     = 1;
    b->LastFrameNum = 0;

    AVRational fps = av_guess_frame_rate(b->fmtCtx, vStream, nullptr);
    if (fps.num > 0 && fps.den > 0) {
        b->FrameRate    = static_cast<uint32_t>(fps.num);
        b->FrameRateDiv = static_cast<uint32_t>(fps.den);
        b->frameDurNs   = (1000000000ULL * static_cast<uint64_t>(fps.den)) / static_cast<uint64_t>(fps.num);
    } else {
        b->FrameRate    = 30;
        b->FrameRateDiv = 1;
        b->frameDurNs   = 33333333ULL;
    }

    b->audStreamIdx = av_find_best_stream(b->fmtCtx, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (b->audStreamIdx >= 0) {
        AVStream* aStream = b->fmtCtx->streams[b->audStreamIdx];
        const AVCodec* aCodec = avcodec_find_decoder(aStream->codecpar->codec_id);
        if (aCodec) {
            b->audCtx = avcodec_alloc_context3(aCodec);
            avcodec_parameters_to_context(b->audCtx, aStream->codecpar);
            if (avcodec_open2(b->audCtx, aCodec, nullptr) == 0) {
                AVChannelLayout outLayout = AV_CHANNEL_LAYOUT_STEREO;
                if (swr_alloc_set_opts2(&b->swrCtx,
                                        &outLayout, AV_SAMPLE_FMT_FLT, 48000,
                                        &b->audCtx->ch_layout, b->audCtx->sample_fmt, b->audCtx->sample_rate,
                                        0, nullptr) == 0 && swr_init(b->swrCtx) == 0) {
                    SDL_AudioSpec spec{ SDL_AUDIO_F32, 2, 48000 };
                    b->audStream = SDL_OpenAudioDeviceStream(
                        SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
                    if (b->audStream) {
                        SDL_ResumeAudioStreamDevice(b->audStream);
                    }
                }
            }
        }
    }

    BINK_TRACE("bink: opened %s: %ux%u %s, %u frames\n", (flags & 0x04000000u) ? "(memory)" : resolved.c_str(), b->Width,
               b->Height, av_get_pix_fmt_name(b->vidCtx->pix_fmt) ? av_get_pix_fmt_name(b->vidCtx->pix_fmt) : "?", b->Frames);
    b->pkt         = av_packet_alloc();
    b->vidFrame    = av_frame_alloc();
    b->audFrame    = av_frame_alloc();
    b->nextFrameNs = SDL_GetTicksNS();

    return b;
}

HBINK BinkOpenWithOptions(const char* name, const void* opts, uint32_t flags) {
    (void)opts;
    return BinkOpen(name, flags);
}

int32_t BinkDoFrame(HBINK b) {
    if (!b || b->paused) return 0;
    if (DecodeNextVideoFrame(b)) {
        b->LastFrameNum = b->FrameNum;
        if (b->FrameNum <= 2)
            BINK_TRACE("bink: frame %u decoded (%s %dx%d, line %d); frame buffers %s, slot %d, Y %p pitch %u\n", b->FrameNum,
                       av_get_pix_fmt_name((AVPixelFormat)b->vidFrame->format), b->vidFrame->width, b->vidFrame->height,
                       b->vidFrame->linesize[0], b->hasRegisteredFB ? "registered" : "NOT registered",
                       b->registeredFB ? b->registeredFB->FrameNum : -1,
                       b->registeredFB ? b->registeredFB->Frames[0].YPlane.Buffer : nullptr,
                       b->registeredFB ? b->registeredFB->Frames[0].YPlane.BufferPitch : 0u);
        UploadToRegisteredFrameBuffers(b);
        return 0;
    }
    if (b->FrameNum <= 2)
        BINK_TRACE("bink: frame %u did not decode (eof %d)\n", b->FrameNum, (int)b->eof);
    return 0;
}

int32_t BinkDoFrameAsync(HBINK b, uint32_t t1, uint32_t t2) {
    (void)t1; (void)t2;
    return BinkDoFrame(b);
}

int32_t BinkDoFrameAsyncWait(HBINK b, int32_t us) {
    (void)b; (void)us;
    return 1;
}

int32_t BinkWait(HBINK b) {
    if (!b || b->paused) return 1;
    return (SDL_GetTicksNS() < b->nextFrameNs) ? 1 : 0;
}

void BinkNextFrame(HBINK b) {
    if (!b) return;
    b->FrameNum++;
    if (b->hasRegisteredFB && b->registeredFB->TotalFrames > 0) {
        b->registeredFB->FrameNum = (b->registeredFB->FrameNum + 1) % b->registeredFB->TotalFrames;
    }

    uint64_t now = SDL_GetTicksNS();
    b->nextFrameNs += b->frameDurNs;
    if (b->nextFrameNs + b->frameDurNs * 4 < now) {
        b->nextFrameNs = now;
    }

    if (b->eof || b->FrameNum > b->Frames) {
        av_seek_frame(b->fmtCtx, b->vidStreamIdx, 0, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(b->vidCtx);
        if (b->audCtx) avcodec_flush_buffers(b->audCtx);
        b->FrameNum = 1;
        b->eof      = false;
    }
}

void BinkGoto(HBINK b, uint32_t frame, uint32_t flags) {
    (void)flags;
    if (!b || !b->fmtCtx) return;
    if (frame <= 1) {
        av_seek_frame(b->fmtCtx, b->vidStreamIdx, 0, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(b->vidCtx);
        if (b->audCtx) avcodec_flush_buffers(b->audCtx);
        b->FrameNum = 1;
        b->eof      = false;
    }
}

int32_t BinkPause(HBINK b, int32_t pause) {
    if (!b) return 0;
    b->paused = (pause != 0);
    if (b->audStream) {
        if (b->paused) SDL_PauseAudioStreamDevice(b->audStream);
        else           SDL_ResumeAudioStreamDevice(b->audStream);
    }
    return b->paused ? 1 : 0;
}

void BinkSetVolume(HBINK b, uint32_t track, int32_t vol) {
    (void)track;
    if (!b || !b->audStream) return;
    float gain = std::clamp(static_cast<float>(vol) / 32768.0f, 0.0f, 2.0f);
    SDL_SetAudioStreamGain(b->audStream, gain);
}

void BinkSetSoundOnOff(HBINK b, int32_t onoff) {
    if (!b) return;
    b->soundEnabled = (onoff != 0);
}

void BinkGetFrameBuffersInfo(HBINK b, void* fbsetRaw) {
    if (!b || !fbsetRaw) return;
    auto* fb = static_cast<BINKFRAMEBUFFERS*>(fbsetRaw);
    memset(fb, 0, sizeof(*fb));

    fb->TotalFrames      = kBinkMaxFrameBuffers;
    fb->YABufferWidth    = (b->Width + 15) & ~15U;
    fb->YABufferHeight   = (b->Height + 15) & ~15U;
    fb->cRcBBufferWidth  = ((b->Width + 1) / 2 + 15) & ~15U;
    fb->cRcBBufferHeight = ((b->Height + 1) / 2 + 15) & ~15U;

    bool hasAlpha = (b->vidCtx && b->vidCtx->pix_fmt == AV_PIX_FMT_YUVA420P);
    for (int i = 0; i < kBinkMaxFrameBuffers; ++i) {
        fb->Frames[i].YPlane.Allocate  = 1;
        fb->Frames[i].cRPlane.Allocate = 1;
        fb->Frames[i].cBPlane.Allocate = 1;
        fb->Frames[i].APlane.Allocate  = hasAlpha ? 1 : 0;
    }
}

void BinkRegisterFrameBuffers(HBINK b, void* fbsetRaw) {
    if (!b || !fbsetRaw) return;
    b->registeredFB    = static_cast<BINKFRAMEBUFFERS*>(fbsetRaw);
    b->hasRegisteredFB = true;
    // Until the first frame is decoded the planes hold zeros, which is bright green in YUV: start them black.
    const BINKFRAMEBUFFERS& fb = *b->registeredFB;
    for (int i = 0; i < fb.TotalFrames && i < kBinkMaxFrameBuffers; ++i) {
        const BINKFRAMEPLANESET& f = fb.Frames[i];
        if (f.YPlane.Buffer)  memset(f.YPlane.Buffer, 0, (size_t)f.YPlane.BufferPitch * fb.YABufferHeight);
        if (f.cRPlane.Buffer) memset(f.cRPlane.Buffer, 128, (size_t)f.cRPlane.BufferPitch * fb.cRcBBufferHeight);
        if (f.cBPlane.Buffer) memset(f.cBPlane.Buffer, 128, (size_t)f.cBPlane.BufferPitch * fb.cRcBBufferHeight);
        if (f.APlane.Buffer)  memset(f.APlane.Buffer, 255, (size_t)f.APlane.BufferPitch * fb.YABufferHeight);
    }
}

int32_t BinkCopyToBuffer(HBINK b, void* dest, int32_t pitch, uint32_t height,
                         uint32_t destx, uint32_t desty, uint32_t flags) {
    if (!b || !b->hasFrame || !dest) return 0;

    uint32_t fmtMask = flags & 0x0FU;
    AVPixelFormat dstFmt = (fmtMask == 5 || fmtMask == 6) ? AV_PIX_FMT_RGBA : AV_PIX_FMT_BGRA;

    b->swsCtx = sws_getCachedContext(
        b->swsCtx,
        b->vidFrame->width, b->vidFrame->height, static_cast<AVPixelFormat>(b->vidFrame->format),
        b->vidFrame->width, b->vidFrame->height, dstFmt,
        SWS_BILINEAR, nullptr, nullptr, nullptr);

    if (!b->swsCtx) return 0;

    uint8_t* dstBase = static_cast<uint8_t*>(dest) + desty * static_cast<uint32_t>(pitch) + destx * 4;
    uint8_t* dstSlice[1]  = { dstBase };
    int      dstStride[1] = { pitch };

    int copyH = std::min<int>(b->vidFrame->height, static_cast<int>(height - desty));
    sws_scale(b->swsCtx, b->vidFrame->data, b->vidFrame->linesize, 0, copyH, dstSlice, dstStride);
    return 0;
}

int32_t BinkCopyToBufferRect(HBINK b, void* dest, int32_t pitch, uint32_t height,
                             uint32_t destx, uint32_t desty, uint32_t srcx, uint32_t srcy,
                             uint32_t srcw, uint32_t srch, uint32_t flags) {
    (void)srcx; (void)srcy; (void)srcw; (void)srch;
    return BinkCopyToBuffer(b, dest, pitch, height, destx, desty, flags);
}

int32_t BinkShouldSkip(HBINK b)                                        { (void)b; return 0; }
void    BinkService(HBINK b)                                           { (void)b; }
void    BinkSetPan(HBINK b, uint32_t track, int32_t pan)               { (void)b; (void)track; (void)pan; }
void    BinkSetSoundTrack(uint32_t count, uint32_t* tracks)            { (void)count; (void)tracks; }
void    BinkSetMemory(void* allocFn, void* freeFn)                     { (void)allocFn; (void)freeFn; }
void    BinkSetIOSize(uint64_t size)                                   { (void)size; }
int32_t BinkSetSoundSystem(void* openFn, uintptr_t param)              { (void)openFn; (void)param; return 1; }
void*   BinkOpenDirectSound(uintptr_t param)                           { (void)param; return nullptr; }
void*   BinkOpenXAudio2(uintptr_t param)                               { (void)param; return nullptr; }
int32_t BinkControlBackgroundIO(HBINK b, uint32_t control)             { (void)b; (void)control; return 0; }
int32_t BinkStartAsyncThread(int32_t threadNum, const void* param)     { (void)threadNum; (void)param; return 1; }
int32_t BinkRequestStopAsyncThread(int32_t threadNum)                  { (void)threadNum; return 1; }
int32_t BinkWaitStopAsyncThread(int32_t threadNum)                     { (void)threadNum; return 1; }
char*   BinkGetError()                                                 { return g_binkLastError; }

} // extern "C"