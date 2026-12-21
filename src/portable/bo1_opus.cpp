// BOZportable: "Compress Sound" (bo1_opus.h). Each .iwd is a zip archive; the streamed sounds in it are stored
// (uncompressed) entries named *.wav holding a 2096-byte snd_asset header and MS-ADPCM data (~400 kbps stereo,
// ~200 kbps mono). They are decoded (lin_audio.cpp's decoder) and encoded as Opus (libopus through FFmpeg, or FFmpeg's
// own encoder) in parallel; every other entry is copied as it is. The game reads the result as snd_asset format 8.
#include "bo1_opus.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <atomic>
#include <cstring>
#include <fstream>
#include <mutex>
#include <thread>
#include <vector>

#include <zlib/zlib.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
}

bool BO1Snd_DecodeStreamFile(const uint8_t *file, size_t len, std::vector<float> &pcm, int &channels, uint32_t &frames);

namespace fs = std::filesystem;

namespace bo1opus
{
namespace
{
constexpr uint32_t kHeaderSize = 2096; // the retail stream header (snd_stream.cpp)
constexpr int kFormatMsAdpcm = 6, kFormatOpus = 8;

uint16_t U16(const unsigned char *p)
{
    return (uint16_t)(p[0] | p[1] << 8);
}
uint32_t U32(const unsigned char *p)
{
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}
void Put16(std::string &s, uint32_t v)
{
    s += (char)(v & 0xFF);
    s += (char)((v >> 8) & 0xFF);
}
void Put32(std::string &s, uint32_t v)
{
    Put16(s, v & 0xFFFF);
    Put16(s, v >> 16);
}
void Set32(std::vector<uint8_t> &b, size_t at, uint32_t v)
{
    b[at] = (uint8_t)v;
    b[at + 1] = (uint8_t)(v >> 8);
    b[at + 2] = (uint8_t)(v >> 16);
    b[at + 3] = (uint8_t)(v >> 24);
}

struct Entry
{
    std::string name;
    uint16_t method = 0, flags = 0, time = 0, date = 0;
    uint32_t crc = 0, compSize = 0, size = 0, localOffset = 0;
    std::string central; // the original central directory record
};

bool ReadDirectory(std::ifstream &in, std::vector<Entry> &out, uint64_t &fileSize, std::string &err)
{
    in.seekg(0, std::ios::end);
    fileSize = (uint64_t)in.tellg();
    const uint64_t back = std::min<uint64_t>(fileSize, 65557);
    std::vector<unsigned char> tail((size_t)back);
    in.seekg((std::streamoff)(fileSize - back));
    if (!in.read((char *)tail.data(), (std::streamsize)back))
    {
        err = "can't read the archive's end";
        return false;
    }
    int64_t eocd = -1;
    for (int64_t i = (int64_t)back - 22; i >= 0; --i)
        if (U32(&tail[(size_t)i]) == 0x06054b50)
        {
            eocd = i;
            break;
        }
    if (eocd < 0)
    {
        err = "not a zip archive";
        return false;
    }
    const unsigned char *e = &tail[(size_t)eocd];
    const uint16_t count = U16(e + 10);
    const uint32_t cdSize = U32(e + 12), cdOffset = U32(e + 16);
    std::vector<unsigned char> cd(cdSize);
    in.seekg(cdOffset);
    if (!in.read((char *)cd.data(), cdSize))
    {
        err = "can't read the archive's directory";
        return false;
    }
    size_t at = 0;
    for (uint16_t i = 0; i < count; ++i)
    {
        if (at + 46 > cd.size() || U32(&cd[at]) != 0x02014b50)
        {
            err = "bad archive directory";
            return false;
        }
        const unsigned char *c = &cd[at];
        Entry en;
        en.flags = U16(c + 8);
        en.method = U16(c + 10);
        en.time = U16(c + 12);
        en.date = U16(c + 14);
        en.crc = U32(c + 16);
        en.compSize = U32(c + 20);
        en.size = U32(c + 24);
        const uint16_t nameLen = U16(c + 28), extraLen = U16(c + 30), commentLen = U16(c + 32);
        en.localOffset = U32(c + 42);
        en.name.assign((const char *)c + 46, nameLen);
        const size_t len = 46u + nameLen + extraLen + commentLen;
        en.central.assign((const char *)c, len);
        out.push_back(std::move(en));
        at += len;
    }
    return true;
}

bool IsStreamName(const std::string &n)
{
    return n.size() > 4 && (n.compare(n.size() - 4, 4, ".wav") == 0 || n.compare(n.size() - 4, 4, ".WAV") == 0);
}

// the entry's data (a stored entry) and the size of its whole local record
bool ReadLocal(std::ifstream &in, const Entry &e, std::vector<uint8_t> *data, uint64_t &recordLen)
{
    unsigned char lh[30];
    in.seekg(e.localOffset);
    if (!in.read((char *)lh, 30) || U32(lh) != 0x04034b50)
        return false;
    const uint64_t dataAt = 30ull + U16(lh + 26) + U16(lh + 28);
    recordLen = dataAt + e.compSize;
    if (e.flags & 8)
    {
        unsigned char sig[4] = {};
        in.seekg((std::streamoff)(e.localOffset + recordLen));
        in.read((char *)sig, 4);
        recordLen += U32(sig) == 0x08074b50 ? 16 : 12;
    }
    if (data)
    {
        data->resize(e.compSize);
        in.seekg((std::streamoff)(e.localOffset + dataAt));
        if (e.compSize && !in.read((char *)data->data(), e.compSize))
            return false;
    }
    return true;
}

// one encoder per thread
struct Encoder
{
    const AVCodec *codec = nullptr;
    bool libopus = false;
    Encoder()
    {
        codec = avcodec_find_encoder_by_name("libopus");
        libopus = codec != nullptr;
        if (!codec)
            codec = avcodec_find_encoder_by_name("opus");
    }
    // PCM (interleaved float, 48 kHz as far as Opus knows) -> the "BOP1" data
    bool Encode(const std::vector<float> &pcm, int ch, uint32_t frames, bool voice, std::vector<uint8_t> &out)
    {
        if (!codec)
            return false;
        AVCodecContext *ctx = avcodec_alloc_context3(codec);
        if (!ctx)
            return false;
        ctx->sample_rate = 48000;
        av_channel_layout_default(&ctx->ch_layout, ch);
        // libopus: transparent for game audio at these rates; FFmpeg's own encoder needs more for the same quality
        int64_t br = voice ? 48000 : ch == 1 ? 64000 : 128000;
        if (!libopus)
            br = br * 3 / 2;
        ctx->bit_rate = br;
        ctx->sample_fmt = AV_SAMPLE_FMT_FLT;
        const enum AVSampleFormat *fmts = nullptr;
        int nFmts = 0;
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(61, 13, 100)
        avcodec_get_supported_config(ctx, codec, AV_CODEC_CONFIG_SAMPLE_FORMAT, 0, (const void **)&fmts, &nFmts);
#else
        fmts = codec->sample_fmts;
        for (const enum AVSampleFormat *f = fmts; f && *f != AV_SAMPLE_FMT_NONE; ++f)
            ++nFmts;
#endif
        if (fmts && nFmts > 0)
        {
            ctx->sample_fmt = fmts[0];
            for (int k = 0; k < nFmts; ++k)
                if (fmts[k] == AV_SAMPLE_FMT_FLT)
                    ctx->sample_fmt = AV_SAMPLE_FMT_FLT;
        }
        ctx->strict_std_compliance = FF_COMPLIANCE_EXPERIMENTAL;
        if (libopus)
        {
            av_opt_set(ctx->priv_data, "application", "audio", 0); // "voip" filters speech: duller lines
            av_opt_set(ctx->priv_data, "frame_duration", "20", 0);
            av_opt_set_int(ctx->priv_data, "vbr", 1, 0);
        }
        if (avcodec_open2(ctx, codec, nullptr) < 0)
        {
            avcodec_free_context(&ctx);
            return false;
        }
        const int frameSize = ctx->frame_size > 0 ? ctx->frame_size : 960;
        if (frameSize != 960)
        {
            avcodec_free_context(&ctx);
            return false; // the decoder counts 20 ms packets
        }
        const int preskip = std::max(0, ctx->initial_padding);
        std::string body;
        uint32_t packets = 0;
        AVFrame *fr = av_frame_alloc();
        AVPacket *pkt = av_packet_alloc();
        bool ok = true;
        auto drain = [&]() {
            int r;
            while ((r = avcodec_receive_packet(ctx, pkt)) >= 0)
            {
                if (pkt->size > 0xFFFF)
                    ok = false;
                Put16(body, (uint32_t)pkt->size);
                body.append((const char *)pkt->data, (size_t)pkt->size);
                ++packets;
                av_packet_unref(pkt);
            }
        };
        for (uint32_t pos = 0; ok && pos < frames; pos += (uint32_t)frameSize)
        {
            fr->nb_samples = frameSize;
            fr->format = ctx->sample_fmt;
            av_channel_layout_copy(&fr->ch_layout, &ctx->ch_layout);
            fr->sample_rate = 48000;
            if (av_frame_get_buffer(fr, 0) < 0)
            {
                ok = false;
                break;
            }
            const uint32_t n = std::min<uint32_t>((uint32_t)frameSize, frames - pos);
            for (int s = 0; s < frameSize; ++s)
                for (int c = 0; c < ch; ++c)
                {
                    const float v = (uint32_t)s < n ? std::clamp(pcm[((size_t)pos + s) * ch + c], -1.0f, 1.0f) : 0.0f;
                    switch (ctx->sample_fmt)
                    {
                    case AV_SAMPLE_FMT_FLT: ((float *)fr->data[0])[s * ch + c] = v; break;
                    case AV_SAMPLE_FMT_FLTP: ((float *)fr->data[c])[s] = v; break;
                    case AV_SAMPLE_FMT_S16: ((int16_t *)fr->data[0])[s * ch + c] = (int16_t)(v * 32767.0f); break;
                    case AV_SAMPLE_FMT_S16P: ((int16_t *)fr->data[c])[s] = (int16_t)(v * 32767.0f); break;
                    default: ok = false; break;
                    }
                }
            fr->pts = pos;
            if (avcodec_send_frame(ctx, fr) < 0)
                ok = false;
            av_frame_unref(fr);
            drain();
        }
        avcodec_send_frame(ctx, nullptr);
        drain();
        av_frame_free(&fr);
        av_packet_free(&pkt);
        avcodec_free_context(&ctx);
        if (!ok)
            return false;
        std::string head = "BOP1";
        Put16(head, (uint32_t)ch);
        Put16(head, (uint32_t)preskip);
        Put32(head, packets);
        Put32(head, frames);
        out.assign(head.begin(), head.end());
        out.insert(out.end(), body.begin(), body.end());
        return true;
    }
};

// a stream entry's new bytes (header + Opus data), or false to keep the entry as it is
bool Transcode(const std::string &name, const std::vector<uint8_t> &in, std::vector<uint8_t> &out, Encoder &enc)
{
    if (in.size() <= kHeaderSize + 16 || U32(in.data() + 16) != kHeaderSize || (int)U32(in.data() + 28) != kFormatMsAdpcm)
        return false;
    std::vector<float> pcm;
    int ch = 0;
    uint32_t frames = 0;
    if (!BO1Snd_DecodeStreamFile(in.data(), in.size(), pcm, ch, frames) || ch < 1 || ch > 2 || !frames)
        return false;
    std::string lower = name;
    for (char &c : lower)
        c = (char)tolower((unsigned char)c);
    const bool voice = lower.find("/vox/") != std::string::npos;
    std::vector<uint8_t> data;
    if (!enc.Encode(pcm, ch, frames, voice, data))
        return false;
    out.assign(in.begin(), in.begin() + kHeaderSize);
    Set32(out, 28, kFormatOpus);
    Set32(out, 40, 0); // no seek table (the whole sound is decoded at once)
    Set32(out, 48, (uint32_t)data.size());
    out.insert(out.end(), data.begin(), data.end());
    // the retail stream reader's length check (snd_stream.cpp): looping streams over 0x106000 bytes are padded
    const uint32_t flags = U32(in.data() + 36);
    if ((flags & 1) && data.size() > 0x106000)
    {
        size_t size = out.size();
        size += (536576 - size % 0x83000) % 0x83000;
        out.resize(size, 0);
    }
    return out.size() < in.size();
}
} // namespace

bool ArchiveHasAdpcm(const fs::path &iwd)
{
    std::ifstream in(iwd, std::ios::binary);
    std::vector<Entry> entries;
    uint64_t size = 0;
    std::string err;
    if (!in || !ReadDirectory(in, entries, size, err))
        return false;
    for (const Entry &e : entries)
    {
        if (e.method != 0 || !IsStreamName(e.name) || e.size <= kHeaderSize)
            continue;
        unsigned char lh[30];
        in.seekg(e.localOffset);
        if (!in.read((char *)lh, 30) || U32(lh) != 0x04034b50)
            return false;
        unsigned char hdr[32];
        in.seekg((std::streamoff)(e.localOffset + 30ull + U16(lh + 26) + U16(lh + 28)));
        if (!in.read((char *)hdr, 32))
            return false;
        // what Compress Sounds converts: not the sounds it leaves alone on purpose (more than 2 channels, or so short
        // that Opus would not make them smaller: the UI typing clicks, under a kilobyte, stayed and the step never
        // showed as done)
        const uint32_t channels = U32(hdr + 12);
        const uint64_t dataBytes = e.size - kHeaderSize;
        if ((int)U32(hdr + 28) == kFormatMsAdpcm && channels >= 1 && channels <= 2 && dataBytes >= 4096)
            return true;
    }
    return false;
}

bool CompressArchive(const fs::path &from, const fs::path &to, const std::function<void(uint64_t, uint64_t)> &progress,
                     Stats &stats, std::string &err)
{
    std::ifstream in(from, std::ios::binary);
    if (!in)
    {
        err = "can't read " + from.string();
        return false;
    }
    std::vector<Entry> entries;
    uint64_t fileSize = 0;
    if (!ReadDirectory(in, entries, fileSize, err))
    {
        err = from.filename().string() + ": " + err;
        return false;
    }
    const fs::path tmp = to.string() + ".part";
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out)
    {
        err = "can't write " + tmp.string();
        return false;
    }
    std::string central;
    uint32_t offset = 0;
    uint64_t done = 0;
    // a core left for the game / launcher, and at most 8 (each holds a sound's PCM: up to ~50 MB for a long track)
    const unsigned hc = std::thread::hardware_concurrency();
    const unsigned workers = std::clamp(hc > 1 ? hc - 1 : 1u, 1u, 8u);
    std::vector<Encoder> encoders(workers);

    // in batches (~256 MB of sounds at a time): read, transcode in parallel, write in order
    size_t i = 0;
    while (i < entries.size())
    {
        struct Job
        {
            size_t index;
            std::vector<uint8_t> data, result;
            bool converted = false;
        };
        std::vector<Job> jobs;
        size_t j = i;
        uint64_t batchBytes = 0;
        for (; j < entries.size() && batchBytes < (256ull << 20); ++j)
        {
            const Entry &e = entries[j];
            if (e.method == 0 && IsStreamName(e.name) && e.size > kHeaderSize)
            {
                Job job;
                job.index = j;
                uint64_t rec = 0;
                if (!ReadLocal(in, e, &job.data, rec))
                {
                    err = "can't read " + e.name + " in " + from.filename().string();
                    return false;
                }
                batchBytes += e.compSize;
                jobs.push_back(std::move(job));
            }
        }
        std::atomic<size_t> next{ 0 };
        std::vector<std::thread> threads;
        for (unsigned w = 0; w < workers && w < jobs.size(); ++w)
            threads.emplace_back([&, w] {
                for (size_t k; (k = next.fetch_add(1)) < jobs.size();)
                {
                    Job &jb = jobs[k];
                    jb.converted = Transcode(entries[jb.index].name, jb.data, jb.result, encoders[w]);
                }
            });
        for (std::thread &t : threads)
            t.join();

        size_t jobAt = 0;
        for (size_t k = i; k < j; ++k)
        {
            const Entry &e = entries[k];
            Job *jb = jobAt < jobs.size() && jobs[jobAt].index == k ? &jobs[jobAt++] : nullptr;
            std::string c;
            if (jb && jb->converted)
            {
                // a new stored entry with the Opus data
                const std::vector<uint8_t> &d = jb->result;
                const uint32_t crc = (uint32_t)crc32(0L, d.data(), (uInt)d.size());
                std::string lh;
                Put32(lh, 0x04034b50);
                Put16(lh, 20);
                Put16(lh, 0);
                Put16(lh, 0);
                Put16(lh, e.time);
                Put16(lh, e.date);
                Put32(lh, crc);
                Put32(lh, (uint32_t)d.size());
                Put32(lh, (uint32_t)d.size());
                Put16(lh, (uint32_t)e.name.size());
                Put16(lh, 0);
                lh += e.name;
                out.write(lh.data(), (std::streamsize)lh.size());
                out.write((const char *)d.data(), (std::streamsize)d.size());
                Put32(c, 0x02014b50);
                Put16(c, 20);
                Put16(c, 20);
                Put16(c, 0);
                Put16(c, 0);
                Put16(c, e.time);
                Put16(c, e.date);
                Put32(c, crc);
                Put32(c, (uint32_t)d.size());
                Put32(c, (uint32_t)d.size());
                Put16(c, (uint32_t)e.name.size());
                Put16(c, 0);
                Put16(c, 0);
                Put16(c, 0);
                Put16(c, 0);
                Put32(c, 0);
                Put32(c, offset);
                c += e.name;
                stats.converted++;
                stats.bytesIn += e.compSize;
                stats.bytesOut += d.size();
                offset += (uint32_t)(lh.size() + d.size());
            }
            else
            {
                // as it is
                uint64_t rec = 0;
                std::vector<uint8_t> raw;
                if (!ReadLocal(in, e, nullptr, rec))
                {
                    err = "bad entry " + e.name + " in " + from.filename().string();
                    return false;
                }
                raw.resize((size_t)rec);
                in.seekg(e.localOffset);
                if (!in.read((char *)raw.data(), (std::streamsize)rec))
                {
                    err = "can't read " + from.filename().string();
                    return false;
                }
                out.write((const char *)raw.data(), (std::streamsize)rec);
                c = e.central;
                c[42] = (char)(offset & 0xFF);
                c[43] = (char)((offset >> 8) & 0xFF);
                c[44] = (char)((offset >> 16) & 0xFF);
                c[45] = (char)((offset >> 24) & 0xFF);
                if (IsStreamName(e.name))
                    stats.kept++;
                offset += (uint32_t)rec;
            }
            central += c;
            done += e.compSize;
            if (progress)
                progress(done, fileSize);
        }
        i = j;
    }
    std::string eocd;
    Put32(eocd, 0x06054b50);
    Put16(eocd, 0);
    Put16(eocd, 0);
    Put16(eocd, (uint32_t)entries.size());
    Put16(eocd, (uint32_t)entries.size());
    Put32(eocd, (uint32_t)central.size());
    Put32(eocd, offset);
    Put16(eocd, 0);
    out.write(central.data(), (std::streamsize)central.size());
    out.write(eocd.data(), (std::streamsize)eocd.size());
    out.close();
    in.close();
    if (!out)
    {
        err = "can't write " + tmp.string() + " (disk full?)";
        return false;
    }
    std::error_code ec;
    fs::rename(tmp, to, ec);
    if (ec)
    {
        fs::remove(to, ec);
        fs::rename(tmp, to, ec);
    }
    if (ec)
    {
        err = "can't replace " + to.string() + ": " + ec.message();
        return false;
    }
    return true;
}
static void WriteWavF32(const fs::path &p, const std::vector<float> &pcm, int ch, uint32_t rate)
{
    std::ofstream o(p, std::ios::binary);
    if (!o)
        return;
    std::string h = "RIFF";
    const uint32_t bytes = (uint32_t)(pcm.size() * 4);
    Put32(h, 36 + bytes);
    h += "WAVEfmt ";
    Put32(h, 16);
    Put16(h, 3);
    Put16(h, (uint32_t)ch);
    Put32(h, rate);
    Put32(h, rate * 4u * (uint32_t)ch);
    Put16(h, 4u * (uint32_t)ch);
    Put16(h, 32);
    h += "data";
    Put32(h, bytes);
    o.write(h.data(), (std::streamsize)h.size());
    o.write((const char *)pcm.data(), (std::streamsize)bytes);
}

std::string SelfTest(const fs::path &iwd, const fs::path &outDir)
{
    std::error_code ec;
    fs::create_directories(outDir, ec);
    const fs::path out = outDir / iwd.filename();
    Stats st;
    std::string err;
    const auto t0 = std::chrono::steady_clock::now();
    if (!CompressArchive(iwd, out, nullptr, st, err))
        return "compress failed: " + err;
    const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    char line[512];
    std::string rep;
    snprintf(line, sizeof(line), "%s: %d sounds converted, %d kept, %.1f MB -> %.1f MB in %.1f s (libopus %d)\n",
             iwd.filename().string().c_str(), st.converted, st.kept, st.bytesIn / 1048576.0, st.bytesOut / 1048576.0, secs,
             Encoder().libopus ? 1 : 0);
    rep += line;
    std::ifstream a(iwd, std::ios::binary), b(out, std::ios::binary);
    std::vector<Entry> ea, eb;
    uint64_t sa = 0, sb = 0;
    if (!ReadDirectory(a, ea, sa, err) || !ReadDirectory(b, eb, sb, err) || ea.size() != eb.size())
        return rep + "re-read failed\n";
    int shown = 0;
    for (size_t i = 0; i < ea.size() && shown < 12; ++i)
    {
        if (!IsStreamName(ea[i].name) || ea[i].method != 0)
            continue;
        std::vector<uint8_t> da, db;
        uint64_t rec = 0;
        if (!ReadLocal(a, ea[i], &da, rec) || !ReadLocal(b, eb[i], &db, rec))
            continue;
        if (db.size() <= kHeaderSize || (int)U32(db.data() + 28) != kFormatOpus)
            continue;
        std::vector<float> pa, pb;
        int ca = 0, cb = 0;
        uint32_t fa = 0, fb = 0;
        const auto d0 = std::chrono::steady_clock::now();
        const bool okA = BO1Snd_DecodeStreamFile(da.data(), da.size(), pa, ca, fa);
        const auto d1 = std::chrono::steady_clock::now();
        const bool okB = BO1Snd_DecodeStreamFile(db.data(), db.size(), pb, cb, fb);
        const auto d2 = std::chrono::steady_clock::now();
        double sig = 0, noise = 0;
        const size_t n = std::min(pa.size(), pb.size());
        for (size_t k = 0; k < n; ++k)
        {
            sig += (double)pa[k] * pa[k];
            const double d = (double)pa[k] - pb[k];
            noise += d * d;
        }
        const double snr = noise > 0 ? 10.0 * std::log10(sig / noise) : 99.0;
        if (shown < 4)
        {
            // listening pairs: the original decode and the Opus one
            fs::create_directories(outDir / "wav", ec);
            std::string stem = ea[i].name;
            for (char &c : stem)
                if (c == '/' || c == '\\')
                    c = '_';
            stem = stem.substr(0, stem.size() - 4);
            const uint32_t rate = U32(da.data() + 8);
            WriteWavF32(outDir / "wav" / (stem + ".orig.wav"), pa, ca, rate);
            WriteWavF32(outDir / "wav" / (stem + ".opus.wav"), pb, cb, rate);
        }
        // the best alignment (a pre-skip error shows as a lag)
        int bestLag = 0;
        double bestNoise = noise;
        double base = 0;
        for (size_t k = 0; k + 2400 * (size_t)std::max(1, ca) < n && k < 48000 * (size_t)std::max(1, ca); ++k)
        {
            const double d = (double)pa[k] - pb[k];
            base += d * d;
        }
        for (int lag = -1200; lag <= 1200; lag += 1)
        {
            if (!lag)
                continue;
            double nz = 0;
            const int chs = std::max(1, ca);
            for (size_t k = 0; k + 2400 * chs < n && k < 48000 * (size_t)chs; ++k)
            {
                const int64_t kb = (int64_t)k + (int64_t)lag * chs;
                if (kb < 0 || kb >= (int64_t)pb.size())
                    continue;
                const double d = (double)pa[k] - pb[(size_t)kb];
                nz += d * d;
            }
            if (nz < base * 0.5 && nz < bestNoise)
            {
                bestNoise = nz;
                bestLag = lag;
            }
        }
        snprintf(line, sizeof(line), "  %s: %s ch %d/%d frames %u/%u, %.0f KB -> %.0f KB, SNR %.1f dB (lag %d), decode %.1f / %.1f ms\n",
                 ea[i].name.c_str(), okA && okB ? "ok" : "DECODE FAILED", ca, cb, fa, fb, da.size() / 1024.0,
                 db.size() / 1024.0, snr, bestLag, std::chrono::duration<double, std::milli>(d1 - d0).count(),
                 std::chrono::duration<double, std::milli>(d2 - d1).count());
        rep += line;
        ++shown;
    }
    return rep;
}
std::string SelfTestFolder(const fs::path &mainDir, const fs::path &outDir)
{
    std::error_code ec;
    fs::path best, bestLoc;
    uint64_t bestBytes = 0, bestLocBytes = 0;
    for (const auto &f : fs::directory_iterator(mainDir, ec))
    {
        if (!f.is_regular_file(ec) || f.path().extension() != ".iwd")
            continue;
        std::ifstream in(f.path(), std::ios::binary);
        std::vector<Entry> entries;
        uint64_t size = 0;
        std::string err;
        if (!ReadDirectory(in, entries, size, err))
            continue;
        uint64_t wav = 0;
        for (const Entry &e : entries)
            if (IsStreamName(e.name))
                wav += e.compSize;
        const bool loc = f.path().filename().string().rfind("localized", 0) == 0;
        if (loc ? wav > bestLocBytes : wav > bestBytes)
            (loc ? bestLoc : best) = f.path(), (loc ? bestLocBytes : bestBytes) = wav;
    }
    std::string rep;
    if (!best.empty())
        rep += SelfTest(best, outDir);
    if (!bestLoc.empty())
        rep += SelfTest(bestLoc, outDir);
    return rep.empty() ? "no archives with sounds\n" : rep;
}
} // namespace bo1opus
