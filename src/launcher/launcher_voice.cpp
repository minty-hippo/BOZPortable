// BOZportable launcher: voice chat audio (microphone, codec, playback).
//
// 20 ms frames at 48 kHz mono. Opus through FFmpeg (libopus if the build has it, else FFmpeg's own Opus encoder);
// if neither opens, 16 kHz mu-law (bigger, but always works). Each talker gets its own SDL audio stream bound to the
// default playback device, so voices mix in SDL. Everything here runs on the lobby network thread.
#include "launcher_net.h"

#include <SDL3/SDL.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
}

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <vector>

namespace bo1l::voice
{
namespace
{
constexpr int kRate = 48000;
constexpr int kFrame = 960; // 20 ms

SDL_AudioStream *g_mic;
SDL_AudioDeviceID g_out;
bool g_ready;
Codec g_codec = Codec::MuLaw;
AVCodecContext *g_enc;
AVFrame *g_encFrame;
AVPacket *g_pkt;
float g_level;
float g_volume = 1.0f;
float g_threshold = 0.3f;
Mode g_mode = Mode::PushToTalk;
Uint64 g_openUntil;
std::vector<float> g_pending;

struct Talker
{
    SDL_AudioStream *stream = nullptr;
    AVCodecContext *dec = nullptr;
    AVFrame *frame = nullptr;
    Uint64 lastHeard = 0;
};
std::map<int, Talker> g_talkers;

void Log(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    bo1l::net::LogLine(buf);
}

bool OpenEncoder()
{
    for (const char *name : { "libopus", "opus" })
    {
        const AVCodec *c = avcodec_find_encoder_by_name(name);
        if (!c)
            continue;
        for (AVSampleFormat fmt : { AV_SAMPLE_FMT_FLTP, AV_SAMPLE_FMT_FLT, AV_SAMPLE_FMT_S16 })
        {
            AVCodecContext *ctx = avcodec_alloc_context3(c);
            ctx->sample_rate = kRate;
            ctx->sample_fmt = fmt;
            av_channel_layout_default(&ctx->ch_layout, 1);
            ctx->bit_rate = 32000;
            ctx->strict_std_compliance = FF_COMPLIANCE_EXPERIMENTAL;
            ctx->frame_size = kFrame;
            av_opt_set(ctx->priv_data, "application", "voip", 0);
            av_opt_set_double(ctx->priv_data, "frame_duration", 20.0, 0);
            if (avcodec_open2(ctx, c, nullptr) == 0)
            {
                if (ctx->frame_size && ctx->frame_size != kFrame)
                {
                    Log("voice: %s wants %d-sample frames; skipping", name, ctx->frame_size);
                    avcodec_free_context(&ctx);
                    break;
                }
                g_enc = ctx;
                g_encFrame = av_frame_alloc();
                g_encFrame->nb_samples = kFrame;
                g_encFrame->format = fmt;
                av_channel_layout_copy(&g_encFrame->ch_layout, &ctx->ch_layout);
                g_encFrame->sample_rate = kRate;
                av_frame_get_buffer(g_encFrame, 0);
                g_pkt = av_packet_alloc();
                Log("voice: codec %s (%s)", name, av_get_sample_fmt_name(fmt));
                return true;
            }
            avcodec_free_context(&ctx);
        }
    }
    return false;
}

uint8_t MuLawEncode(float f)
{
    int s = (int)std::clamp(f * 32767.0f, -32767.0f, 32767.0f);
    const int sign = s < 0 ? 0x80 : 0;
    if (s < 0)
        s = -s;
    s = std::min(s + 132, 32767);
    int exp = 7;
    for (int mask = 0x4000; exp > 0 && !(s & mask); mask >>= 1)
        --exp;
    const int mant = (s >> (exp + 3)) & 0x0F;
    return (uint8_t)~(sign | (exp << 4) | mant);
}

float MuLawDecode(uint8_t u)
{
    u = (uint8_t)~u;
    const int sign = u & 0x80, exp = (u >> 4) & 7, mant = u & 0x0F;
    int s = ((mant << 3) + 132) << exp;
    s -= 132;
    return (float)(sign ? -s : s) / 32767.0f;
}

Talker &GetTalker(int id)
{
    Talker &t = g_talkers[id];
    if (!t.stream && g_out)
    {
        const SDL_AudioSpec spec = { SDL_AUDIO_F32, 1, kRate };
        t.stream = SDL_CreateAudioStream(&spec, nullptr);
        if (t.stream)
        {
            SDL_BindAudioStream(g_out, t.stream);
            SDL_SetAudioStreamGain(t.stream, g_volume);
        }
    }
    return t;
}
} // namespace

bool Init()
{
    if (g_ready)
        return true;
    if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO))
    {
        Log("voice: no audio (%s)", SDL_GetError());
        return false;
    }
    const SDL_AudioSpec spec = { SDL_AUDIO_F32, 1, kRate };
    g_out = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec);
    if (!g_out)
        Log("voice: no playback device (%s)", SDL_GetError());
    g_mic = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_RECORDING, &spec, nullptr, nullptr);
    if (g_mic)
        SDL_ResumeAudioStreamDevice(g_mic);
    else
        Log("voice: no microphone (%s)", SDL_GetError());
    g_codec = OpenEncoder() ? Codec::Opus : Codec::MuLaw;
    if (g_codec == Codec::MuLaw)
        Log("voice: Opus unavailable, using mu-law");
    g_ready = true;
    return true;
}

void Shutdown()
{
    for (auto &kv : g_talkers)
    {
        if (kv.second.stream)
            SDL_DestroyAudioStream(kv.second.stream);
        if (kv.second.dec)
            avcodec_free_context(&kv.second.dec);
        if (kv.second.frame)
            av_frame_free(&kv.second.frame);
    }
    g_talkers.clear();
    if (g_mic)
        SDL_DestroyAudioStream(g_mic);
    g_mic = nullptr;
    if (g_out)
        SDL_CloseAudioDevice(g_out);
    g_out = 0;
    if (g_enc)
        avcodec_free_context(&g_enc);
    if (g_encFrame)
        av_frame_free(&g_encFrame);
    if (g_pkt)
        av_packet_free(&g_pkt);
    g_ready = false;
}

void Configure(Mode mode, float volume, float threshold)
{
    g_mode = mode;
    g_volume = std::clamp(volume, 0.0f, 2.0f);
    g_threshold = std::clamp(threshold, 0.0f, 1.0f);
    for (auto &kv : g_talkers)
        if (kv.second.stream)
            SDL_SetAudioStreamGain(kv.second.stream, g_volume);
}

float MicLevel()
{
    return g_level;
}

bool HasMic()
{
    return g_mic != nullptr;
}

bool Capture(bool pttDown, std::vector<std::vector<uint8_t>> &out, Codec *codec, bool *transmitting)
{
    *codec = g_codec;
    *transmitting = false;
    if (!g_mic)
        return false;
    int avail = SDL_GetAudioStreamAvailable(g_mic);
    while (avail >= (int)sizeof(float))
    {
        float buf[kFrame];
        const int got = SDL_GetAudioStreamData(g_mic, buf, std::min<int>(avail, (int)sizeof(buf)));
        if (got <= 0)
            break;
        g_pending.insert(g_pending.end(), buf, buf + got / (int)sizeof(float));
        avail -= got;
    }
    const Uint64 now = SDL_GetTicks();
    while ((int)g_pending.size() >= kFrame)
    {
        float frame[kFrame];
        std::copy(g_pending.begin(), g_pending.begin() + kFrame, frame);
        g_pending.erase(g_pending.begin(), g_pending.begin() + kFrame);
        double sum = 0;
        for (float f : frame)
            sum += (double)f * f;
        const float rms = (float)std::sqrt(sum / kFrame);
        g_level = std::max(rms, g_level * 0.85f);
        bool send = false;
        if (g_mode == Mode::PushToTalk)
            send = pttDown;
        else if (g_mode == Mode::OpenMic)
        {
            // sensitivity 0..1 -> RMS gate (higher sensitivity = quieter speech opens it)
            const float gate = 0.002f + (1.0f - g_threshold) * (1.0f - g_threshold) * 0.08f;
            if (rms > gate)
                g_openUntil = now + 350;
            send = now < g_openUntil;
        }
        if (!send)
            continue;
        *transmitting = true;
        std::vector<uint8_t> pkt;
        if (g_codec == Codec::Opus && g_enc)
        {
            av_frame_make_writable(g_encFrame);
            if (g_encFrame->format == AV_SAMPLE_FMT_S16)
            {
                int16_t *d = (int16_t *)g_encFrame->data[0];
                for (int i = 0; i < kFrame; ++i)
                    d[i] = (int16_t)std::clamp(frame[i] * 32767.0f, -32767.0f, 32767.0f);
            }
            else
                memcpy(g_encFrame->data[0], frame, sizeof(frame));
            if (avcodec_send_frame(g_enc, g_encFrame) == 0)
                while (avcodec_receive_packet(g_enc, g_pkt) == 0)
                {
                    out.emplace_back(g_pkt->data, g_pkt->data + g_pkt->size);
                    av_packet_unref(g_pkt);
                }
        }
        else
        {
            pkt.resize(kFrame / 3);
            for (int i = 0; i < kFrame / 3; ++i)
                pkt[i] = MuLawEncode((frame[i * 3] + frame[i * 3 + 1] + frame[i * 3 + 2]) / 3.0f);
            out.push_back(std::move(pkt));
        }
    }
    if (out.empty() && !*transmitting)
        g_level *= 0.9f;
    return !out.empty();
}

void Play(int talker, Codec codec, const uint8_t *data, int len)
{
    if (!g_out || len <= 0)
        return;
    Talker &t = GetTalker(talker);
    if (!t.stream)
        return;
    t.lastHeard = SDL_GetTicks();
    // keep latency down: drop what is queued when it piles up (network bursts)
    if (SDL_GetAudioStreamQueued(t.stream) > (int)(kRate * sizeof(float) / 4))
        SDL_ClearAudioStream(t.stream);
    if (codec == Codec::MuLaw)
    {
        std::vector<float> pcm((size_t)len * 3);
        for (int i = 0; i < len; ++i)
        {
            const float f = MuLawDecode(data[i]);
            pcm[(size_t)i * 3] = pcm[(size_t)i * 3 + 1] = pcm[(size_t)i * 3 + 2] = f;
        }
        SDL_PutAudioStreamData(t.stream, pcm.data(), (int)(pcm.size() * sizeof(float)));
        return;
    }
    if (!t.dec)
    {
        const AVCodec *c = avcodec_find_decoder_by_name("libopus");
        if (!c)
            c = avcodec_find_decoder(AV_CODEC_ID_OPUS);
        if (!c)
            return;
        t.dec = avcodec_alloc_context3(c);
        t.dec->sample_rate = kRate;
        av_channel_layout_default(&t.dec->ch_layout, 1);
        if (avcodec_open2(t.dec, c, nullptr) != 0)
        {
            avcodec_free_context(&t.dec);
            return;
        }
        t.frame = av_frame_alloc();
    }
    // the decoder may read past the packet (FFmpeg wants AV_INPUT_BUFFER_PADDING_SIZE zero bytes after it): a padded copy
    if (len > 1500 || (codec != Codec::Opus))
        return;
    uint8_t padded[1500 + AV_INPUT_BUFFER_PADDING_SIZE] = {};
    memcpy(padded, data, (size_t)len);
    AVPacket *pkt = av_packet_alloc();
    pkt->data = padded;
    pkt->size = len;
    if (avcodec_send_packet(t.dec, pkt) == 0)
    {
        while (avcodec_receive_frame(t.dec, t.frame) == 0)
        {
            const int n = t.frame->nb_samples;
            std::vector<float> pcm((size_t)n);
            if (t.frame->format == AV_SAMPLE_FMT_FLTP || t.frame->format == AV_SAMPLE_FMT_FLT)
                memcpy(pcm.data(), t.frame->data[0], (size_t)n * sizeof(float));
            else if (t.frame->format == AV_SAMPLE_FMT_S16 || t.frame->format == AV_SAMPLE_FMT_S16P)
                for (int i = 0; i < n; ++i)
                    pcm[(size_t)i] = ((int16_t *)t.frame->data[0])[i * (t.frame->format == AV_SAMPLE_FMT_S16 ? t.frame->ch_layout.nb_channels : 1)] / 32767.0f;
            if (t.frame->sample_rate && t.frame->sample_rate != kRate)
            {
                const SDL_AudioSpec in = { SDL_AUDIO_F32, 1, t.frame->sample_rate };
                SDL_SetAudioStreamFormat(t.stream, &in, nullptr);
            }
            SDL_PutAudioStreamData(t.stream, pcm.data(), (int)(pcm.size() * sizeof(float)));
            av_frame_unref(t.frame);
        }
    }
    pkt->data = nullptr;
    pkt->size = 0;
    av_packet_free(&pkt);
}

void DropTalker(int talker)
{
    auto it = g_talkers.find(talker);
    if (it == g_talkers.end())
        return;
    if (it->second.stream)
        SDL_DestroyAudioStream(it->second.stream);
    if (it->second.dec)
        avcodec_free_context(&it->second.dec);
    if (it->second.frame)
        av_frame_free(&it->second.frame);
    g_talkers.erase(it);
}
} // namespace bo1l::voice
