#include "lin_local.h"
#include <sound/snd.h>
#include <sound/snd_utils.h>
#include <sound/snd_bank.h>

#include <SDL3/SDL.h>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <mutex>
#include <thread>
#include <string>
#include <unordered_map>
#include <memory>
#include <vector>

void Com_Printf(int channel, const char *fmt, ...);
const char *__cdecl Dvar_GetString(const char *dvarName);
#include <qcommon/unzip.h>
#include <filesystem>
extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/mem.h>
}

namespace {
// One-shot audio diagnostics (first N sounds per run) so a bad decode or bad gain shows up in console_mp.log.
std::atomic<int> g_diagStarts{0};
std::atomic<int> g_diagGains{0};
constexpr int kDiagMaxStarts = 40;
constexpr int kDiagMaxGains  = 24;

inline float SafeGain(float g) {
    if (!std::isfinite(g)) return 0.0f;
    return std::clamp(g, 0.0f, 4.0f);
}
} // namespace

using LinAudioMixFn = void (*)(float* outInterleaved, int frameCount, int channels);

namespace {

constexpr int kDefaultSampleRate = 48000;
constexpr int kMixQuantumFrames  = 256;

SDL_AudioStream*  g_audioStream   = nullptr;
LinAudioMixFn     g_mixCallback   = nullptr;
int               g_channels      = 2;
int               g_sampleRate    = kDefaultSampleRate;
std::atomic<bool> g_audioMuted{ false };

std::vector<float> g_mixScratch;

void SDLCALL Lin_AudioStreamCallback(void* userdata,
                                     SDL_AudioStream* stream,
                                     int additional_amount,
                                     int total_amount) {
    (void)userdata;
    (void)total_amount;

    if (additional_amount <= 0 || !g_mixCallback) {
        return;
    }

    const int bytesPerFrame = static_cast<int>(sizeof(float)) * g_channels;
    const int framesNeeded  = (additional_amount + bytesPerFrame - 1) / bytesPerFrame;

    const int quantaToMix    = (framesNeeded + kMixQuantumFrames - 1) / kMixQuantumFrames;
    const int totalFrames    = quantaToMix * kMixQuantumFrames;
    const size_t totalFloats = static_cast<size_t>(totalFrames) * static_cast<size_t>(g_channels);

    if (g_mixScratch.size() < totalFloats) {
        g_mixScratch.resize(totalFloats);
    }

    if (g_audioMuted.load(std::memory_order_relaxed)) {
        memset(g_mixScratch.data(), 0, totalFloats * sizeof(float));
    } else {
        for (int q = 0; q < quantaToMix; ++q) {
            float* blockDst = g_mixScratch.data()
                            + static_cast<size_t>(q) * kMixQuantumFrames * g_channels;
            memset(blockDst, 0, static_cast<size_t>(kMixQuantumFrames * g_channels) * sizeof(float));
            g_mixCallback(blockDst, kMixQuantumFrames, g_channels);
        }

        for (size_t i = 0; i < totalFloats; ++i) {
            const float x = g_mixScratch[i];
            g_mixScratch[i] = std::isfinite(x) ? std::clamp(x, -1.0f, 1.0f) : 0.0f;
        }
    }

    SDL_PutAudioStreamData(stream, g_mixScratch.data(), totalFrames * bytesPerFrame);
}

} // namespace

bool Lin_AudioInit(int sampleRate, int channels, LinAudioMixFn mixCallback) {
    if (g_audioStream) {
        return true;
    }

    if (!(SDL_WasInit(SDL_INIT_AUDIO) & SDL_INIT_AUDIO)) {
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            fprintf(stderr, "[AUDIO] SDL_InitSubSystem(SDL_INIT_AUDIO) failed: %s\n", SDL_GetError());
            return false;
        }
    }

    g_sampleRate  = (sampleRate > 0) ? sampleRate : kDefaultSampleRate;
    g_channels    = (channels == 6) ? 6 : 2;
    g_mixCallback = mixCallback;

    SDL_AudioSpec srcSpec{};
    srcSpec.format   = SDL_AUDIO_F32;
    srcSpec.channels = g_channels;
    srcSpec.freq     = g_sampleRate;

    SDL_AudioStreamCallback cb = mixCallback ? Lin_AudioStreamCallback : nullptr;

    g_audioStream = SDL_OpenAudioDeviceStream(
        SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,
        &srcSpec,
        cb,
        nullptr
    );

    if (!g_audioStream) {
        fprintf(stderr, "[AUDIO] SDL_OpenAudioDeviceStream failed: %s\n", SDL_GetError());
        return false;
    }

    g_mixScratch.resize(static_cast<size_t>(kMixQuantumFrames * 4 * g_channels), 0.0f);

    if (!SDL_ResumeAudioStreamDevice(g_audioStream)) {
        fprintf(stderr, "[AUDIO] SDL_ResumeAudioStreamDevice failed: %s\n", SDL_GetError());
        SDL_DestroyAudioStream(g_audioStream);
        g_audioStream = nullptr;
        return false;
    }

    fprintf(stdout, "[AUDIO] SDL3 stream active (%d Hz, %d ch, F32, %s mode)\n",
            g_sampleRate, g_channels, mixCallback ? "callback" : "push");
    return true;
}

void Lin_AudioShutdown() {
    if (g_audioStream) {
        SDL_PauseAudioStreamDevice(g_audioStream);
        SDL_DestroyAudioStream(g_audioStream);
        g_audioStream = nullptr;
    }
    g_mixCallback = nullptr;
    g_mixScratch.clear();
}

void Lin_AudioSetPaused(bool paused) {
    if (!g_audioStream) return;
    if (paused) SDL_PauseAudioStreamDevice(g_audioStream);
    else        SDL_ResumeAudioStreamDevice(g_audioStream);
}

void Lin_AudioSetMuted(bool muted) {
    g_audioMuted.store(muted, std::memory_order_relaxed);
}

void Lin_AudioSetMasterGain(float gain) {
    if (!g_audioStream) return;
    SDL_SetAudioStreamGain(g_audioStream, std::clamp(gain, 0.0f, 2.0f));
}

void Lin_AudioPushPCM(const float* interleavedSamples, int frameCount) {
    if (!g_audioStream || !interleavedSamples || frameCount <= 0) return;

    const int bytesPerFrame  = static_cast<int>(sizeof(float)) * g_channels;
    const int maxQueuedBytes = (g_sampleRate * 60 / 1000) * bytesPerFrame;
    if (SDL_GetAudioStreamQueued(g_audioStream) > maxQueuedBytes) {
        SDL_ClearAudioStream(g_audioStream);
    }

    SDL_PutAudioStreamData(g_audioStream, interleavedSamples, frameCount * bytesPerFrame);
}

int Lin_AudioGetQueuedFrames() {
    if (!g_audioStream) return 0;
    const int bytesPerFrame = static_cast<int>(sizeof(float)) * g_channels;
    return SDL_GetAudioStreamQueued(g_audioStream) / bytesPerFrame;
}

// ============================================================================
// Engine Sound Driver Hooks (replaces snd_driver_xaudio2.cpp on Linux)
// ============================================================================
struct Font_s;

namespace {

constexpr int kMaxVoices = 74; // SND_MAX_VOICES

struct LinVoiceState {
    bool active = false;
    bool paused = false;
    bool looping = false;
    bool finished = false;
    int channels = 1;
    int sampleRate = 48000;
    uint32_t frameCount = 0;
    double playPos = 0.0;
    float pitch = 1.0f;
    float pitchScale = 1.0f; // mod: on top of the engine's pitch (8-player ghost voices)
    float gain[2][2] = { { 1.0f, 0.0f }, { 0.0f, 1.0f } }; // [outCh][inCh]
    long long samplesPlayed = 0;
    std::vector<float> pcm;
};

std::mutex g_voicesMutex;
LinVoiceState g_voices[kMaxVoices];

inline int16_t ReadLE16(const uint8_t* p) {
    return static_cast<int16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8));
}

inline int32_t ReadLE24(const uint8_t* p) {
    int32_t v = static_cast<int32_t>(p[0]) | (static_cast<int32_t>(p[1]) << 8) | (static_cast<int32_t>(p[2]) << 16);
    if (v & 0x800000) v |= ~0xFFFFFF;
    return v;
}

inline int32_t ReadLE32(const uint8_t* p) {
    return static_cast<int32_t>(
        static_cast<uint32_t>(p[0]) |
        (static_cast<uint32_t>(p[1]) << 8) |
        (static_cast<uint32_t>(p[2]) << 16) |
        (static_cast<uint32_t>(p[3]) << 24));
}

bool DecodeMsAdpcm(const uint8_t* data, uint32_t dataSize, int channels, uint32_t blockSize,
                   uint32_t frameCount, std::vector<float>& outPcm) {
    static constexpr int kAdaptTable[16] = {
        230, 230, 230, 230, 307, 409, 512, 614,
        768, 614, 512, 409, 307, 230, 230, 230
    };
    static constexpr int kCoeff1[7] = { 256, 512, 0, 192, 240, 460, 392 };
    static constexpr int kCoeff2[7] = { 0, -256, 0, 64, 0, -208, -232 };

    if (channels < 1 || channels > 2 || !data || dataSize == 0) return false;
    if (blockSize == 0) blockSize = (channels == 1) ? 256u : 512u;
    const uint32_t headerBytes = static_cast<uint32_t>(7 * channels);
    if (blockSize <= headerBytes) return false;

    outPcm.clear();
    outPcm.reserve(static_cast<size_t>(frameCount) * channels);

    uint32_t offset = 0;
    while (offset + headerBytes <= dataSize && (frameCount == 0 || outPcm.size() < static_cast<size_t>(frameCount) * channels)) {
        const uint8_t* blk = data + offset;
        const uint32_t avail = std::min(blockSize, dataSize - offset);
        const uint8_t* ptr = blk;

        int pred[2]{};
        int delta[2]{};
        int samp1[2]{};
        int samp2[2]{};

        for (int c = 0; c < channels; ++c) pred[c] = std::min<int>(*ptr++, 6);
        for (int c = 0; c < channels; ++c) { delta[c] = ReadLE16(ptr); ptr += 2; }
        for (int c = 0; c < channels; ++c) { samp1[c] = ReadLE16(ptr); ptr += 2; }
        for (int c = 0; c < channels; ++c) { samp2[c] = ReadLE16(ptr); ptr += 2; }

        for (int c = 0; c < channels; ++c) outPcm.push_back(samp2[c] / 32768.0f);
        for (int c = 0; c < channels; ++c) outPcm.push_back(samp1[c] / 32768.0f);

        auto stepNibble = [&](int c, int nibble) {
            int signedNibble = (nibble >= 8) ? (nibble - 16) : nibble;
            int predictor = ((samp1[c] * kCoeff1[pred[c]]) + (samp2[c] * kCoeff2[pred[c]])) / 256;
            predictor += signedNibble * delta[c];
            int clamped = std::clamp(predictor, -32768, 32767);
            samp2[c] = samp1[c];
            samp1[c] = clamped;
            delta[c] = std::max(16, (kAdaptTable[nibble & 0xF] * delta[c]) / 256);
            outPcm.push_back(clamped / 32768.0f);
        };

        const uint32_t dataBytes = avail - headerBytes;
        if (channels == 1) {
            for (uint32_t i = 0; i < dataBytes; ++i) {
                uint8_t b = ptr[i];
                stepNibble(0, (b >> 4) & 0xF);
                stepNibble(0, b & 0xF);
            }
        } else {
            for (uint32_t i = 0; i < dataBytes; ++i) {
                uint8_t b = ptr[i];
                stepNibble(0, (b >> 4) & 0xF);
                stepNibble(1, b & 0xF);
            }
        }
        offset += blockSize;
    }

    if (frameCount > 0 && outPcm.size() > static_cast<size_t>(frameCount) * channels) {
        outPcm.resize(static_cast<size_t>(frameCount) * channels);
    }
    return !outPcm.empty();
}

bool DecodeSndRaw(const snd_asset* snd, const uint8_t* raw, uint32_t rawSize, std::vector<float>& outPcm,
                  int& outChannels, uint32_t& outFrames);

// xWMA (snd_asset format 7, what XAudio2 plays natively): raw WMAv2 packets of a fixed block size, one per
// seek-table entry. FFmpeg's wmav2 decoder needs the encoder bit rate (it sizes the superframe bit fields from it),
// which the asset does not store, so try the standard xWMA rates and keep the cleanest decode.
bool DecodeXWmaAt(const snd_asset* snd, const uint8_t* raw, uint32_t blockAlign, uint32_t packets, int64_t bitRate,
                  std::vector<float>& out, int& errors) {
    const AVCodec* codec = avcodec_find_decoder(AV_CODEC_ID_WMAV2);
    if (!codec)
        return false;
    AVCodecContext* ctx = avcodec_alloc_context3(codec);
    if (!ctx)
        return false;
    ctx->sample_rate = static_cast<int>(snd->frame_rate);
    av_channel_layout_default(&ctx->ch_layout, static_cast<int>(snd->channel_count));
    ctx->bit_rate = bitRate;
    ctx->block_align = static_cast<int>(blockAlign);
    ctx->extradata = static_cast<uint8_t*>(av_mallocz(6 + AV_INPUT_BUFFER_PADDING_SIZE));
    ctx->extradata_size = 6;
    ctx->extradata[4] = 31; // encode options as xWMA writes them: exp VLC, bit reservoir, variable block length
    bool ok = avcodec_open2(ctx, codec, nullptr) == 0;
    AVPacket* pkt = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    std::vector<uint8_t> buf(blockAlign + AV_INPUT_BUFFER_PADDING_SIZE);
    const int ch = static_cast<int>(snd->channel_count);
    errors = 0;
    for (uint32_t p = 0; ok && p <= packets; ++p) {
        int sent;
        if (p < packets) {
            std::memcpy(buf.data(), raw + static_cast<size_t>(p) * blockAlign, blockAlign);
            std::memset(buf.data() + blockAlign, 0, AV_INPUT_BUFFER_PADDING_SIZE);
            pkt->data = buf.data();
            pkt->size = static_cast<int>(blockAlign);
            sent = avcodec_send_packet(ctx, pkt);
        } else {
            sent = avcodec_send_packet(ctx, nullptr); // drain: short sounds sit in the decoder until flushed
        }
        if (sent < 0 && p < packets) {
            ++errors;
            continue;
        }
        while (avcodec_receive_frame(ctx, frame) == 0) {
            const int n = frame->nb_samples;
            const size_t base = out.size();
            out.resize(base + static_cast<size_t>(n) * ch);
            for (int c = 0; c < ch; ++c) {
                const float* src = reinterpret_cast<const float*>(frame->extended_data[frame->format == AV_SAMPLE_FMT_FLTP ? c : 0]);
                for (int k = 0; k < n; ++k)
                    out[base + static_cast<size_t>(k) * ch + c] =
                        frame->format == AV_SAMPLE_FMT_FLTP ? src[k] : src[static_cast<size_t>(k) * ch + c];
            }
            av_frame_unref(frame);
        }
    }
    av_frame_free(&frame);
    av_packet_free(&pkt);
    avcodec_free_context(&ctx);
    return ok;
}

bool DecodeXWma(const snd_asset* snd, const uint8_t* raw, uint32_t rawSize, std::vector<float>& outPcm,
                int& outChannels, uint32_t& outFrames) {
    const int ch = static_cast<int>(snd->channel_count);
    if (ch < 1 || ch > 2)
        return false;
    static std::atomic<int> s_wmaFailDiag{0};
    uint32_t packets = snd->seek_table_count ? snd->seek_table_count : 1;
    uint32_t blockAlign = rawSize / packets;
    if (!blockAlign || blockAlign * packets != rawSize) {
        // seek table does not give the packet count: fall back to the common xWMA block sizes that divide the data
        static const uint32_t kAligns[] = { 2230, 4459, 8917, 1487, 929, 5945, 2304, 1536, 1485, 1008, 2731, 4096, 6827, 5462, 1280, 8192 };
        blockAlign = 0;
        for (uint32_t a : kAligns)
            if (rawSize % a == 0) { blockAlign = a; break; }
        if (!blockAlign) {
            if (s_wmaFailDiag.fetch_add(1) < 20)
                Com_Printf(9, "[lin_audio] xwma: no block size for data %u (seek %u, frames %u, ch %d, rate %u)\n", rawSize,
                           snd->seek_table_count, snd->frame_count, ch, snd->frame_rate);
            return false;
        }
        packets = rawSize / blockAlign;
    }
    static const int64_t kRates[] = { 192000, 160000, 96000, 64000, 48000, 32000, 20000 }; // xWMA avg bytes/s * 8
    std::vector<float> best;
    int bestScore = -1;
    for (int64_t rate : kRates) {
        std::vector<float> pcm;
        int errors = 0;
        if (!DecodeXWmaAt(snd, raw, blockAlign, packets, rate, pcm, errors))
            continue;
        const uint32_t frames = static_cast<uint32_t>(pcm.size() / ch);
        if (!frames)
            continue;
        // prefer no errors, then the frame count closest to the asset's, then sane levels
        const uint32_t want = snd->frame_count ? snd->frame_count : frames;
        const uint32_t diff = frames > want ? frames - want : want - frames;
        float peak = 0.0f;
        bool finite = true;
        for (float x : pcm) {
            if (!std::isfinite(x)) { finite = false; break; }
            peak = std::max(peak, std::fabs(x));
        }
        if (!finite || peak > 4.0f)
            continue;
        const int score = 1000000 - errors * 100000 - static_cast<int>(std::min<uint32_t>(diff, 99999u));
        if (score > bestScore) {
            bestScore = score;
            best.swap(pcm);
        }
    }
    if (bestScore < 0) {
        if (s_wmaFailDiag.fetch_add(1) < 20)
            Com_Printf(9, "[lin_audio] xwma: no rate decoded (data %u = %u x %u, frames %u, ch %d, rate %u)\n", rawSize, packets,
                       blockAlign, snd->frame_count, ch, snd->frame_rate);
        return false;
    }
    outChannels = ch;
    outFrames = static_cast<uint32_t>(best.size() / ch);
    if (snd->frame_count && snd->frame_count < outFrames) {
        outFrames = snd->frame_count;
        best.resize(static_cast<size_t>(outFrames) * ch);
    }
    outPcm.swap(best);
    return outFrames > 0;
}

// BOZportable Opus sounds (SND_ASSET_FORMAT_BOZ_OPUS, made by the launcher's "Compress Sound": bo1_opus.cpp).
// Data: "BOP1", u16 channels, u16 pre-skip, u32 packets, u32 frames, then each packet as u16 size + bytes (20 ms at
// 48 kHz). Long sounds decode in parallel slices, each started 4 packets early so the decoder has settled.
constexpr int kOpusFrame = 960;
bool DecodeOpusSlice(const std::vector<std::pair<const uint8_t*, uint16_t>>& packets, size_t first, size_t end,
                     size_t warm, int ch, float* out, uint32_t outFrames, uint32_t preskip) {
    const AVCodec* codec = avcodec_find_decoder_by_name("libopus");
    if (!codec)
        codec = avcodec_find_decoder(AV_CODEC_ID_OPUS);
    if (!codec)
        return false;
    AVCodecContext* ctx = avcodec_alloc_context3(codec);
    if (!ctx)
        return false;
    ctx->sample_rate = 48000;
    av_channel_layout_default(&ctx->ch_layout, ch);
    ctx->request_sample_fmt = AV_SAMPLE_FMT_FLT;
    bool ok = avcodec_open2(ctx, codec, nullptr) >= 0;
    AVPacket* pkt = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    std::vector<uint8_t> padded;
    const size_t start = first >= warm ? first - warm : 0;
    // output position (in frames, before the pre-skip) of the packet `start`
    int64_t pos = static_cast<int64_t>(start) * kOpusFrame;
    for (size_t i = start; ok && i < end; ++i) {
        padded.assign(packets[i].first, packets[i].first + packets[i].second);
        padded.resize(packets[i].second + AV_INPUT_BUFFER_PADDING_SIZE, 0);
        pkt->data = padded.data();
        pkt->size = packets[i].second;
        if (avcodec_send_packet(ctx, pkt) < 0) {
            pos += kOpusFrame; // a bad packet: silence for its 20 ms
            continue;
        }
        while (avcodec_receive_frame(ctx, frame) >= 0) {
            const int n = frame->nb_samples;
            const int fch = frame->ch_layout.nb_channels;
            const bool keep = i >= first;
            for (int s = 0; keep && s < n; ++s) {
                const int64_t at = pos + s - static_cast<int64_t>(preskip);
                if (at < 0 || at >= static_cast<int64_t>(outFrames))
                    continue;
                for (int c = 0; c < ch; ++c) {
                    const int sc = std::min(c, fch - 1);
                    float v = 0.0f;
                    if (frame->format == AV_SAMPLE_FMT_FLTP)
                        v = reinterpret_cast<const float*>(frame->extended_data[sc])[s];
                    else if (frame->format == AV_SAMPLE_FMT_FLT)
                        v = reinterpret_cast<const float*>(frame->extended_data[0])[s * fch + sc];
                    else if (frame->format == AV_SAMPLE_FMT_S16)
                        v = reinterpret_cast<const int16_t*>(frame->extended_data[0])[s * fch + sc] / 32768.0f;
                    else if (frame->format == AV_SAMPLE_FMT_S16P)
                        v = reinterpret_cast<const int16_t*>(frame->extended_data[sc])[s] / 32768.0f;
                    out[static_cast<size_t>(at) * ch + c] = v;
                }
            }
            pos += n;
            av_frame_unref(frame);
        }
    }
    av_frame_free(&frame);
    av_packet_free(&pkt);
    avcodec_free_context(&ctx);
    return ok;
}

bool DecodeBozOpus(const snd_asset* snd, const uint8_t* raw, uint32_t rawSize, std::vector<float>& outPcm,
                   int& outChannels, uint32_t& outFrames) {
    if (rawSize < 16 || std::memcmp(raw, "BOP1", 4) != 0)
        return false;
    const int ch = ReadLE16(raw + 4);
    const uint32_t preskip = static_cast<uint16_t>(ReadLE16(raw + 6));
    const uint32_t count = ReadLE32(raw + 8);
    const uint32_t frames = ReadLE32(raw + 12);
    if (ch < 1 || ch > 2 || !frames)
        return false;
    std::vector<std::pair<const uint8_t*, uint16_t>> packets;
    packets.reserve(count);
    size_t at = 16;
    for (uint32_t i = 0; i < count && at + 2 <= rawSize; ++i) {
        const uint16_t n = static_cast<uint16_t>(ReadLE16(raw + at));
        if (at + 2 + n > rawSize)
            break;
        packets.emplace_back(raw + at + 2, n);
        at += 2 + n;
    }
    outChannels = ch;
    outFrames = snd && snd->frame_count && snd->frame_count < frames ? snd->frame_count : frames;
    outPcm.assign(static_cast<size_t>(outFrames) * ch, 0.0f);
    // slices of at least ~10 s, at most one per core
    const size_t perSlice = 500;
    const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
    const size_t slices = std::min<size_t>(std::max<size_t>(1, packets.size() / perSlice), cores);
    if (slices <= 1)
        return DecodeOpusSlice(packets, 0, packets.size(), 0, ch, outPcm.data(), outFrames, preskip);
    std::vector<std::thread> threads;
    std::atomic<bool> ok{ true };
    for (size_t s = 0; s < slices; ++s) {
        const size_t a = packets.size() * s / slices, b = packets.size() * (s + 1) / slices;
        threads.emplace_back([&, a, b] {
            if (!DecodeOpusSlice(packets, a, b, 4, ch, outPcm.data(), outFrames, preskip))
                ok = false;
        });
    }
    for (std::thread& t : threads)
        t.join();
    return ok;
}

bool DecodeSndAsset(const snd_asset* snd, std::vector<float>& outPcm, int& outChannels, uint32_t& outFrames) {
    if (!snd || !snd->data)
        return false;
    return DecodeSndRaw(snd, reinterpret_cast<const uint8_t*>((const char*)snd->data), snd->data_size, outPcm,
                        outChannels, outFrames);
}

bool DecodeSndRaw(const snd_asset* snd, const uint8_t* raw, uint32_t rawSize, std::vector<float>& outPcm,
                  int& outChannels, uint32_t& outFrames) {
    if (!snd || !raw || rawSize == 0 || snd->channel_count == 0 || snd->frame_rate == 0) {
        return false;
    }
    outChannels = static_cast<int>(std::min<unsigned int>(snd->channel_count, 2));
    const int srcCh = static_cast<int>(snd->channel_count);

    if (snd->format == SND_ASSET_FORMAT_MSADPCM) {
        // Retail XAudio2 driver: nBlockAlign = 262 * channels (512 samples per block per channel).
        // snd_asset::block_size is the streaming buffer size (e.g. 67072), not the ADPCM block alignment.
        if (srcCh <= 2 && DecodeMsAdpcm(raw, rawSize, srcCh, 262u * static_cast<uint32_t>(srcCh), snd->frame_count, outPcm)) {
            outChannels = srcCh;
            outFrames = static_cast<uint32_t>(outPcm.size() / outChannels);
            return true;
        }
        return false;
    }

    if (snd->format == SND_ASSET_FORMAT_PCMS16) {
        const uint32_t totalFrames = rawSize / (static_cast<uint32_t>(srcCh) * 2u);
        outFrames = (snd->frame_count > 0 && snd->frame_count < totalFrames) ? snd->frame_count : totalFrames;
        outPcm.resize(static_cast<size_t>(outFrames) * outChannels);
        for (uint32_t f = 0; f < outFrames; ++f) {
            for (int c = 0; c < outChannels; ++c) {
                outPcm[static_cast<size_t>(f) * outChannels + c] =
                    ReadLE16(raw + (static_cast<size_t>(f) * srcCh + c) * 2) / 32768.0f;
            }
        }
        return outFrames > 0;
    }

    if (snd->format == SND_ASSET_FORMAT_PCMS24) {
        const uint32_t totalFrames = rawSize / (static_cast<uint32_t>(srcCh) * 3u);
        outFrames = (snd->frame_count > 0 && snd->frame_count < totalFrames) ? snd->frame_count : totalFrames;
        outPcm.resize(static_cast<size_t>(outFrames) * outChannels);
        for (uint32_t f = 0; f < outFrames; ++f) {
            for (int c = 0; c < outChannels; ++c) {
                outPcm[static_cast<size_t>(f) * outChannels + c] =
                    ReadLE24(raw + (static_cast<size_t>(f) * srcCh + c) * 3) / 8388608.0f;
            }
        }
        return outFrames > 0;
    }

    if (snd->format == SND_ASSET_FORMAT_PCMS32) {
        const uint32_t totalFrames = rawSize / (static_cast<uint32_t>(srcCh) * 4u);
        outFrames = (snd->frame_count > 0 && snd->frame_count < totalFrames) ? snd->frame_count : totalFrames;
        outPcm.resize(static_cast<size_t>(outFrames) * outChannels);
        for (uint32_t f = 0; f < outFrames; ++f) {
            for (int c = 0; c < outChannels; ++c) {
                outPcm[static_cast<size_t>(f) * outChannels + c] =
                    static_cast<float>(ReadLE32(raw + (static_cast<size_t>(f) * srcCh + c) * 4) / 2147483648.0);
            }
        }
        return outFrames > 0;
    }

    if (snd->format == SND_ASSET_FORMAT_IEEE) {
        const uint32_t totalFrames = rawSize / (static_cast<uint32_t>(srcCh) * 4u);
        outFrames = (snd->frame_count > 0 && snd->frame_count < totalFrames) ? snd->frame_count : totalFrames;
        outPcm.resize(static_cast<size_t>(outFrames) * outChannels);
        const float* fp = reinterpret_cast<const float*>(raw);
        for (uint32_t f = 0; f < outFrames; ++f) {
            for (int c = 0; c < outChannels; ++c) {
                outPcm[static_cast<size_t>(f) * outChannels + c] = fp[static_cast<size_t>(f) * srcCh + c];
            }
        }
        return outFrames > 0;
    }

    if (snd->format == SND_ASSET_FORMAT_WMA) {
        return DecodeXWma(snd, raw, rawSize, outPcm, outChannels, outFrames);
    }

    if (static_cast<int>(snd->format) == 8 /* BOZportable Opus */) {
        return DecodeBozOpus(snd, raw, rawSize, outPcm, outChannels, outFrames);
    }

    return false;
}

} // namespace

static void SD_MixFrame(float* outInterleaved, int frameCount, int channels) {
    if (!outInterleaved || frameCount <= 0 || channels <= 0) return;
    std::lock_guard<std::mutex> lock(g_voicesMutex);

    for (int i = 0; i < kMaxVoices; ++i) {
        LinVoiceState& v = g_voices[i];
        if (!v.active || v.paused || v.finished || v.frameCount == 0 || v.pcm.empty()) {
            continue;
        }

        const double step = (static_cast<double>(v.sampleRate) * static_cast<double>(v.pitch) * v.pitchScale) /
                            static_cast<double>(g_sampleRate);
        const int srcCh = v.channels;
        const uint32_t maxFrame = v.frameCount;

        for (int f = 0; f < frameCount; ++f) {
            uint32_t idx0 = static_cast<uint32_t>(v.playPos);
            if (idx0 >= maxFrame) {
                if (v.looping) {
                    v.playPos = std::fmod(v.playPos, static_cast<double>(maxFrame));
                    idx0 = static_cast<uint32_t>(v.playPos);
                } else {
                    v.finished = true;
                    v.active = false;
                    break;
                }
            }

            const float frac = static_cast<float>(v.playPos - static_cast<double>(idx0));
            uint32_t idx1 = idx0 + 1;
            if (idx1 >= maxFrame) {
                idx1 = v.looping ? 0 : idx0;
            }

            float s0 = v.pcm[static_cast<size_t>(idx0) * srcCh] * (1.0f - frac) +
                       v.pcm[static_cast<size_t>(idx1) * srcCh] * frac;
            float s1 = (srcCh > 1)
                ? (v.pcm[static_cast<size_t>(idx0) * srcCh + 1] * (1.0f - frac) +
                   v.pcm[static_cast<size_t>(idx1) * srcCh + 1] * frac)
                : s0;

            float outL = s0 * v.gain[0][0] + ((srcCh > 1) ? (s1 * v.gain[0][1]) : 0.0f);
            float outR = (srcCh > 1)
                ? (s0 * v.gain[1][0] + s1 * v.gain[1][1])
                : (s0 * v.gain[1][0]);

            float* dst = outInterleaved + static_cast<size_t>(f) * channels;
            dst[0] += outL;
            if (channels > 1) {
                dst[1] += outR;
            }

            v.playPos += step;
            v.samplesPlayed += 1;
        }
    }
}

char SD_Init() {
    return Lin_AudioInit(kDefaultSampleRate, 2, SD_MixFrame) ? 1 : 0;
}

void SD_Shutdown() {
    Lin_AudioShutdown();
    std::lock_guard<std::mutex> lock(g_voicesMutex);
    for (int i = 0; i < kMaxVoices; ++i) {
        g_voices[i] = LinVoiceState{};
    }
}

void SD_PreUpdate() {
    int finishedVoices[kMaxVoices];
    int count = 0;
    {
        std::lock_guard<std::mutex> lock(g_voicesMutex);
        for (int i = 0; i < kMaxVoices; ++i) {
            if (g_voices[i].finished) {
                g_voices[i].finished = false;
                finishedVoices[count++] = i;
            }
        }
    }
    for (int i = 0; i < count; ++i) {
        SND_StopVoice(finishedVoices[i]);
    }
    void BO1_ExportLauncherMusic();
    BO1_ExportLauncherMusic();
}

void SD_UpdateVoice(unsigned int voiceIndex);

namespace {
// Streamed sounds (SoundFile type 2): the retail XAudio2 driver streams these from sound\*.wav in the iwds.
// Each file is a snd_asset header (header_size bytes, 2096 in retail) followed by MS-ADPCM data. We read and
// decode the whole file once and keep recent ones in a small cache.
struct DecodedSound {
    std::vector<float> pcm;
    int channels = 1;
    uint32_t frames = 0;
    unsigned int rate = 48000;
};
std::mutex g_streamCacheMutex;
std::unordered_map<std::string, std::shared_ptr<const DecodedSound>> g_streamCache;
size_t g_streamCacheBytes = 0;
constexpr size_t kStreamCacheMaxBytes = 192u << 20;
constexpr size_t kStreamCacheMaxEntryBytes = 48u << 20;

// The sound thread is not an FS thread (FS_FOpenFileRead asserts/refuses there), so streamed files are read
// straight from the iwds with a private unzip handle per archive, like the retail stream thread's own reader.
struct IwdEntry { int archive; unsigned long pos; };
std::mutex g_iwdMutex;
bool g_iwdIndexed = false;
std::vector<std::string> g_iwdPaths;
std::vector<unzFile> g_iwdHandles;
std::unordered_map<std::string, IwdEntry> g_iwdIndex;

std::filesystem::path GameMainDir() {
    // fs_basepath when the engine has it; otherwise the working directory (the launchers start the game there)
    std::error_code ec;
    const char* base = Dvar_GetString("fs_b"); // fs_basepath is registered as "fs_b" in this engine
    std::filesystem::path root = (base && *base) ? std::filesystem::path(base) : std::filesystem::current_path(ec);
    if (!std::filesystem::is_directory(root / "main", ec))
        root = std::filesystem::current_path(ec);
    return root / "main";
}

std::string NormalizeSoundPath(const char* name) {
    std::string n(name);
    for (char& c : n) {
        if (c == '\\') c = '/';
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return n;
}

void BuildIwdIndexLocked() {
    g_iwdIndexed = true;
    std::error_code ec;
    const std::filesystem::path mainDir = GameMainDir();
    std::vector<std::filesystem::path> iwds;
    for (const auto& e : std::filesystem::directory_iterator(mainDir, ec)) {
        if (e.is_regular_file(ec) && e.path().extension() == ".iwd")
            iwds.push_back(e.path());
    }
    std::sort(iwds.begin(), iwds.end()); // later archives override earlier ones, as in the FS search order
    for (const auto& path : iwds) {
        unzFile z = unzOpen(path.string().c_str());
        if (!z)
            continue;
        const int archive = static_cast<int>(g_iwdHandles.size());
        g_iwdHandles.push_back(z);
        g_iwdPaths.push_back(path.string());
        for (int r = unzGoToFirstFile(z); r == UNZ_OK; r = unzGoToNextFile(z)) {
            char name[260];
            unz_file_info info;
            if (unzGetCurrentFileInfo(z, &info, name, sizeof(name), nullptr, 0, nullptr, 0) != UNZ_OK)
                continue;
            const size_t len = std::strlen(name);
            if (len < 4 || !std::strstr(name, "sound"))
                continue;
            unsigned long pos = 0;
            unzGetCurrentFileInfoPosition(z, &pos);
            g_iwdIndex[NormalizeSoundPath(name)] = IwdEntry{ archive, pos };
        }
    }
    Com_Printf(9, "[lin_audio] indexed %zu streamed sound files in %zu iwds under %s\n", g_iwdIndex.size(),
               g_iwdHandles.size(), mainDir.string().c_str());
}

bool ReadSoundFile(const char* filename, std::vector<uint8_t>& file) {
    std::lock_guard<std::mutex> lock(g_iwdMutex);
    if (!g_iwdIndexed)
        BuildIwdIndexLocked();
    const std::string key = NormalizeSoundPath(filename);
    // loose file in main/ wins (mods, dev builds)
    {
        std::error_code ec;
        const auto loose = GameMainDir() / key;
        if (std::filesystem::is_regular_file(loose, ec)) {
            FILE* f = std::fopen(loose.string().c_str(), "rb");
            if (f) {
                std::fseek(f, 0, SEEK_END);
                const long n = std::ftell(f);
                std::fseek(f, 0, SEEK_SET);
                file.resize(n > 0 ? static_cast<size_t>(n) : 0);
                const bool ok = n > 0 && std::fread(file.data(), 1, file.size(), f) == file.size();
                std::fclose(f);
                if (ok)
                    return true;
            }
        }
    }
    auto it = g_iwdIndex.find(key);
    if (it == g_iwdIndex.end()) {
        // localized aliases name "english\sound\vox\..."; the localized iwds store "sound/vox/..."
        const size_t slash = key.find('/');
        if (slash != std::string::npos && key.compare(0, 6, "sound/") != 0)
            it = g_iwdIndex.find(key.substr(slash + 1));
        if (it == g_iwdIndex.end())
            return false;
    }
    unzFile z = g_iwdHandles[it->second.archive];
    if (unzSetCurrentFileInfoPosition(z, it->second.pos) != UNZ_OK)
        return false;
    unz_file_info info;
    if (unzGetCurrentFileInfo(z, &info, nullptr, 0, nullptr, 0, nullptr, 0) != UNZ_OK || unzOpenCurrentFile(z) != UNZ_OK)
        return false;
    file.resize(info.uncompressed_size);
    const int got = file.empty() ? 0 : unzReadCurrentFile(z, file.data(), static_cast<unsigned>(file.size()));
    unzCloseCurrentFile(z);
    return got == static_cast<int>(file.size());
}

std::shared_ptr<const DecodedSound> LoadStreamedSound(const char* filename, const char** why) {
    {
        std::lock_guard<std::mutex> lock(g_streamCacheMutex);
        auto it = g_streamCache.find(filename);
        if (it != g_streamCache.end())
            return it->second;
    }
    std::vector<uint8_t> file;
    if (!ReadSoundFile(filename, file)) { *why = "stream file not found"; return nullptr; }
    const int len = static_cast<int>(file.size());
    if (len < static_cast<int>(sizeof(snd_asset))) { *why = "stream file short"; return nullptr; }
    snd_asset hdr;
    std::memcpy(&hdr, file.data(), sizeof(hdr)); // on-disk layout == retail struct (pointer fields are 4-byte slots)
    if (hdr.header_size < sizeof(snd_asset) || hdr.header_size >= static_cast<unsigned int>(len)) { *why = "stream header bad"; return nullptr; }
    uint32_t dataSize = static_cast<uint32_t>(len) - hdr.header_size;
    if (hdr.data_size && hdr.data_size < dataSize)
        dataSize = hdr.data_size;
    auto out = std::make_shared<DecodedSound>();
    if (!DecodeSndRaw(&hdr, file.data() + hdr.header_size, dataSize, out->pcm, out->channels, out->frames)) {
        *why = "stream decode failed";
        return nullptr;
    }
    out->rate = hdr.frame_rate;
    const size_t bytes = out->pcm.size() * sizeof(float);
    if (bytes <= kStreamCacheMaxEntryBytes) {
        std::lock_guard<std::mutex> lock(g_streamCacheMutex);
        if (g_streamCacheBytes + bytes > kStreamCacheMaxBytes) {
            g_streamCache.clear(); // simple: drop everything; voices own their samples
            g_streamCacheBytes = 0;
        }
        g_streamCache.emplace(filename, out);
        g_streamCacheBytes += bytes;
    }
    return out;
}
} // namespace

int SD_StartAlias(SndStartAliasInfo* startAliasInfo, unsigned int voice) {
    if (!startAliasInfo || !startAliasInfo->alias || !startAliasInfo->alias->soundFile || voice >= kMaxVoices) {
        return -1;
    }

    SoundFile* sf = startAliasInfo->alias->soundFile;
    static std::atomic<int> s_diagFails{0};
    auto failDiag = [&](const char* why, int fmt) {
        if (s_diagFails.fetch_add(1) < 60
            || (startAliasInfo->alias->name && std::strstr((const char*)startAliasInfo->alias->name, "teleporter"))) {
            const char* aliasName = startAliasInfo->alias->name;
            const char* streamName = (sf->type == 2 && sf->u.streamSnd) ? (const char*)sf->u.streamSnd->filename : "";
            Com_Printf(9, "[lin_audio] skip '%s': %s (exists %d type %d fmt %d) %s\n", aliasName ? aliasName : "?", why,
                       (int)sf->exists, (int)sf->type, fmt, streamName ? streamName : "");
        }
        return -1;
    };
    if (!sf->exists)
        return failDiag("file missing", -1);

    std::vector<float> decoded;
    int ch = 1;
    uint32_t frames = 0;
    unsigned int rate = 0;
    const snd_asset* snd = nullptr;
    if (sf->type == 2 && sf->u.streamSnd && sf->u.streamSnd->filename) {
        const char* why = "?";
        std::shared_ptr<const DecodedSound> st = LoadStreamedSound((const char*)sf->u.streamSnd->filename, &why);
        if (!st)
            return failDiag(why, -1);
        decoded = st->pcm; // the voice owns its samples (the cache may be cleared)
        ch = st->channels;
        frames = st->frames;
        rate = st->rate;
    } else {
        if (sf->type != 1 || !sf->u.loadSnd)
            return failDiag("unknown sound file type", -1);
        snd = &sf->u.loadSnd->sound;
        // xWMA decodes are expensive (several trial rates); keep them, keyed by the asset data they came from
        static std::mutex s_wmaCacheMutex;
        static std::unordered_map<const void*, std::shared_ptr<const DecodedSound>> s_wmaCache;
        const void* wmaKey = (const char*)snd->data;
        if (snd->format == SND_ASSET_FORMAT_WMA) {
            std::lock_guard<std::mutex> lock(s_wmaCacheMutex);
            auto it = s_wmaCache.find(wmaKey);
            if (it != s_wmaCache.end() && it->second->frames && it->second->rate == snd->frame_rate) {
                decoded = it->second->pcm;
                ch = it->second->channels;
                frames = it->second->frames;
            }
        }
        if (decoded.empty() && DecodeSndAsset(snd, decoded, ch, frames) && snd->format == SND_ASSET_FORMAT_WMA) {
            auto d = std::make_shared<DecodedSound>();
            d->pcm = decoded;
            d->channels = ch;
            d->frames = frames;
            d->rate = snd->frame_rate;
            std::lock_guard<std::mutex> lock(s_wmaCacheMutex);
            if (s_wmaCache.size() > 2048)
                s_wmaCache.clear();
            s_wmaCache[wmaKey] = d;
        }
        if (decoded.empty()) {
            if (snd->format == SND_ASSET_FORMAT_WMA || snd->format == SND_ASSET_FORMAT_MP3) {
                static std::atomic<int> s_wmaDump{0};
                if (s_wmaDump.fetch_add(1) < 6) {
                    const uint8_t* d = reinterpret_cast<const uint8_t*>((const char*)snd->data);
                    char hex[80] = {};
                    for (int i = 0; d && i < 24 && i < (int)snd->data_size; ++i)
                        std::snprintf(hex + i * 3, 4, "%02x ", d[i]);
                    Com_Printf(9, "[lin_audio] compressed '%s' fmt %d ch %u rate %u frames %u hdr %u block %u buffer %u seek %u data %u: %s\n",
                               startAliasInfo->alias->name ? (const char*)startAliasInfo->alias->name : "?", (int)snd->format,
                               snd->channel_count, snd->frame_rate, snd->frame_count, snd->header_size, snd->block_size,
                               snd->buffer_size, snd->seek_table_count, snd->data_size, hex);
                }
            }
            return failDiag("decode failed", (int)snd->format);
        }
        rate = snd->frame_rate;
    }

    // Drop NaN/inf samples (garbage data would otherwise poison the whole mix) and measure the peak.
    float peak = 0.0f;
    size_t clipped = 0;
    for (float& x : decoded) {
        if (!std::isfinite(x)) { x = 0.0f; ++clipped; continue; }
        const float a = std::fabs(x);
        if (a > peak) peak = a;
        if (a > 1.0f) { x = std::clamp(x, -1.0f, 1.0f); ++clipped; }
    }
    // BOZportable: the random perk machine's teleporter sounds (from the DLC asset zones) are always logged
    const bool alwaysLog = startAliasInfo->alias->name && std::strstr((const char*)startAliasInfo->alias->name, "teleporter");
    if (g_diagStarts.fetch_add(1) < kDiagMaxStarts || alwaysLog) {
        const char* aliasName = startAliasInfo->alias->name;
        Com_Printf(9, "[lin_audio] start '%s' %s ch=%d rate=%u frames=%u -> peak=%.3f bad=%zu\n",
                   aliasName ? aliasName : "?", snd ? "loaded" : "streamed", ch, rate, frames, peak, clipped);
    }

    const bool isLooping = (startAliasInfo->alias->flags & 1) != 0;

    // mod (8 players): Zombies players 5-8 (by their place among the players, not the entity number) speak the four characters' lines reversed and pitched down
    float pitchScale = 1.0f;
    {
        const char* aliasName = startAliasInfo->alias->name;
        const unsigned int ent = startAliasInfo->sndEnt.field.entIndex;
        // by type: Dvar_GetString asserts on an int / bool dvar (it did, for every voice line played)
        auto dvarOn = [](const char *name, bool def) {
            const dvar_s *d = Dvar_FindVar(name);
            if (!d)
                return def;
            if (d->type == DVAR_TYPE_STRING || d->type == DVAR_TYPE_ENUM)
                return d->current.string && d->current.string[0] && d->current.string[0] != '0';
            if (d->type == DVAR_TYPE_BOOL)
                return d->current.enabled;
            return d->current.integer != 0;
        };
        extern int __cdecl CG_ZombiesPlayerSlot(int clientNum); // the player's place among the players (5-8: 4-7)
        if (!isLooping && aliasName && !std::strncmp(aliasName, "vox_plr_", 8) && ent >= 4 && ent < 32
            && CG_ZombiesPlayerSlot((int)ent) >= 4
            && dvarOn("zombiemode", false) && dvarOn("bo1_8p_ghosts", true) && ch > 0) {
            for (uint32_t a = 0, b = frames ? frames - 1 : 0; a < b; ++a, --b)
                for (int c = 0; c < ch; ++c)
                    std::swap(decoded[static_cast<size_t>(a) * ch + c], decoded[static_cast<size_t>(b) * ch + c]);
            pitchScale = 0.8f;
        }
    }
    const unsigned int total_msec = isLooping
        ? 0u
        : (startAliasInfo->startDelay
           + static_cast<unsigned int>(static_cast<double>(frames) * 1000.0 / (static_cast<double>(rate) * pitchScale)));

    {
        std::lock_guard<std::mutex> lock(g_voicesMutex);
        LinVoiceState& v = g_voices[voice];
        v.active = true;
        v.paused = false;
        v.looping = isLooping;
        v.finished = false;
        v.channels = ch;
        v.sampleRate = static_cast<int>(rate);
        v.frameCount = frames;
        v.playPos = 0.0;
        v.pitch = 1.0f;
        v.pitchScale = pitchScale;
        v.gain[0][0] = 1.0f;
        v.gain[0][1] = 0.0f;
        v.gain[1][0] = (ch == 1) ? 1.0f : 0.0f;
        v.gain[1][1] = (ch == 1) ? 0.0f : 1.0f;
        v.samplesPlayed = 0;
        v.pcm = std::move(decoded);
    }

    SND_SetSoundFileVoiceInfo(voice, ch, rate, total_msec, 0, SFLS_LOADED);
    SND_SetVoiceStartInfo(voice, startAliasInfo);
    SD_UpdateVoice(voice);

    return startAliasInfo->playbackId;
}

void SD_StopVoice(int voiceIndex) {
    if (voiceIndex < 0 || voiceIndex >= kMaxVoices) return;
    std::lock_guard<std::mutex> lock(g_voicesMutex);
    g_voices[voiceIndex].active = false;
    g_voices[voiceIndex].finished = false;
    g_voices[voiceIndex].pcm.clear();
}

void SD_PauseVoice(int voiceIndex) {
    if (voiceIndex < 0 || voiceIndex >= kMaxVoices) return;
    std::lock_guard<std::mutex> lock(g_voicesMutex);
    g_voices[voiceIndex].paused = true;
}

void SD_UnpauseVoice(int voiceIndex) {
    if (voiceIndex < 0 || voiceIndex >= kMaxVoices) return;
    std::lock_guard<std::mutex> lock(g_voicesMutex);
    g_voices[voiceIndex].paused = false;
}

void SD_UpdateVoice(unsigned int voiceIndex) {
    if (voiceIndex >= kMaxVoices) return;
    snd_voice_t* voice = &g_snd.voice[voiceIndex];
    if (!voice->alias) return;

    float pitch = static_cast<float>(SND_GetPitch(voice));
    if (!(pitch > 0.05f && pitch < 8.0f)) {
        pitch = 1.0f;
    }

    const float dry = std::clamp(voice->dryLevel, 0.0f, 2.0f);
    const int inCh = std::clamp(voice->pan.input_channel_count, 1, 2);

    float g00 = Snd_SpeakerMapGetVolume(&voice->pan, 0, 0) * dry;
    float g10 = Snd_SpeakerMapGetVolume(&voice->pan, 0, 1) * dry;
    float g01 = (inCh > 1) ? (Snd_SpeakerMapGetVolume(&voice->pan, 1, 0) * dry) : 0.0f;
    float g11 = (inCh > 1) ? (Snd_SpeakerMapGetVolume(&voice->pan, 1, 1) * dry) : 0.0f;

    if (g_diagGains.fetch_add(1) < kDiagMaxGains) {
        Com_Printf(9, "[lin_audio] voice %u gains raw=(%.3f %.3f %.3f %.3f) dry=%.3f pitch=%.3f inCh=%d\n",
                   voiceIndex, g00, g01, g10, g11, voice->dryLevel, pitch, inCh);
    }
    g00 = SafeGain(g00); g01 = SafeGain(g01); g10 = SafeGain(g10); g11 = SafeGain(g11);

    std::lock_guard<std::mutex> lock(g_voicesMutex);
    LinVoiceState& v = g_voices[voiceIndex];
    v.paused = voice->paused;
    v.pitch = pitch;
    v.gain[0][0] = g00;
    v.gain[0][1] = g01;
    v.gain[1][0] = g10;
    v.gain[1][1] = g11;
}

long long SD_BO1SamplesPlayed(int voiceIndex) {
    if (voiceIndex < 0 || voiceIndex >= kMaxVoices) return 0;
    std::lock_guard<std::mutex> lock(g_voicesMutex);
    return g_voices[voiceIndex].samplesPlayed;
}

void SD_TruncateAudioDeviceNames(Font_s* font, float scale, int size) {
    (void)font;
    (void)scale;
    (void)size;
}
// The launcher's "Compress Sound" (bo1_opus.cpp): a streamed sound file (snd_asset header + data) decoded to float PCM
bool BO1Snd_DecodeStreamFile(const uint8_t* file, size_t len, std::vector<float>& pcm, int& channels, uint32_t& frames) {
    if (!file || len < sizeof(snd_asset))
        return false;
    snd_asset hdr;
    std::memcpy(&hdr, file, sizeof(hdr));
    if (hdr.header_size < sizeof(snd_asset) || hdr.header_size >= len)
        return false;
    uint32_t dataSize = static_cast<uint32_t>(len - hdr.header_size);
    if (hdr.data_size && hdr.data_size < dataSize)
        dataSize = hdr.data_size;
    return DecodeSndRaw(&hdr, file + hdr.header_size, dataSize, pcm, channels, frames);
}


// BOZportable: the launcher's music (launcher_music.cpp): Five's elevator muzak ("mus_elevator_muzak", a sound inside
// zombie_pentagon.ff, which the DLC asset zones load on every zombie map), written once as
// <game>/launcher/launcher_music.wav from the player's own game files the first time a map has it loaded.
void BO1_ExportLauncherMusic() {
    static bool s_done;
    static uint64_t s_lastTry;
    if (s_done)
        return;
    const uint64_t now = SDL_GetTicks();
    if (now - s_lastTry < 3000)
        return;
    s_lastTry = now;
    std::error_code ec;
    const std::filesystem::path out = GameMainDir().parent_path() / "launcher" / "launcher_music.wav";
    if (std::filesystem::exists(out, ec)) {
        s_done = true;
        return;
    }
    snd_alias_list_t* list = SND_FindAlias("mus_elevator_muzak");
    if (!list || !list->head || !list->head->soundFile)
        return; // not loaded yet (or never: a map without the DLC asset zones)
    s_done = true;
    SoundFile* sf = list->head->soundFile;
    std::vector<float> pcm;
    int ch = 1;
    uint32_t frames = 0;
    unsigned int rate = 0;
    if (sf->type == 2 && sf->u.streamSnd && sf->u.streamSnd->filename) {
        const char* why = "?";
        std::shared_ptr<const DecodedSound> st = LoadStreamedSound((const char*)sf->u.streamSnd->filename, &why);
        if (st) {
            pcm = st->pcm;
            ch = st->channels;
            frames = st->frames;
            rate = st->rate;
        }
    } else if (sf->type == 1 && sf->u.loadSnd) {
        const snd_asset* snd = &sf->u.loadSnd->sound;
        if (DecodeSndAsset(snd, pcm, ch, frames))
            rate = snd->frame_rate;
    }
    if (pcm.empty() || !frames || !rate || ch < 1 || ch > 8) {
        Com_Printf(9, "[lin_audio] launcher music: could not decode mus_elevator_muzak\n");
        return;
    }
    std::filesystem::create_directories(out.parent_path(), ec);
    FILE* f = nullptr;
#ifdef _WIN32
    _wfopen_s(&f, out.wstring().c_str(), L"wb");
#else
    f = std::fopen(out.string().c_str(), "wb");
#endif
    if (!f)
        return;
    const uint32_t dataBytes = (uint32_t)(pcm.size() * 2);
    auto put32 = [f](uint32_t v) { std::fwrite(&v, 4, 1, f); };
    auto put16 = [f](uint16_t v) { std::fwrite(&v, 2, 1, f); };
    std::fwrite("RIFF", 1, 4, f);
    put32(36 + dataBytes);
    std::fwrite("WAVEfmt ", 1, 8, f);
    put32(16);
    put16(1);
    put16((uint16_t)ch);
    put32(rate);
    put32(rate * ch * 2);
    put16((uint16_t)(ch * 2));
    put16(16);
    std::fwrite("data", 1, 4, f);
    put32(dataBytes);
    std::vector<int16_t> pcm16(pcm.size());
    for (size_t i = 0; i < pcm.size(); ++i)
        pcm16[i] = (int16_t)std::lround(std::clamp(pcm[i], -1.0f, 1.0f) * 32767.0f);
    std::fwrite(pcm16.data(), 2, pcm16.size(), f);
    std::fclose(f);
    Com_Printf(9, "[lin_audio] launcher music: wrote %s (%u frames, %d ch, %u Hz)\n", out.string().c_str(), frames, ch, rate);
}
