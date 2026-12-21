#include "launcher_music.h"

#include <zlib/zlib.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

// lin_audio.cpp: decodes a LoadedSound (its 32-bit snd_asset as the fastfile stores it, plus the sound data)
bool BO1Snd_DecodeLoadedAsset(const uint8_t *asset, const uint8_t *data, uint32_t dataSize, std::vector<float> &pcm,
                              int &channels, uint32_t &frames);

namespace fs = std::filesystem;

namespace bo1l
{
namespace
{
SDL_AudioStream *g_stream;
Uint8 *g_wav;
Uint32 g_wavLen;
float g_fade;
Uint64 g_lastTick;

std::thread g_worker;
std::atomic<int> g_state{ 0 }; // 0 not started, 1 working, 2 the wav is ready, 3 failed
std::atomic<bool> g_stop{ false };

fs::path FindZone(const fs::path &gameDir)
{
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(gameDir / "zone", fs::directory_options::follow_directory_symlink |
                                                                          fs::directory_options::skip_permission_denied, ec);
         !ec && it != fs::recursive_directory_iterator(); it.increment(ec))
    {
        std::error_code fe;
        if (it->is_regular_file(fe) && it->path().filename() == "zombie_pentagon.ff")
            return it->path();
    }
    return {};
}

// inflates zombie_pentagon.ff until the muzak's LoadedSound has gone by: name pointer (-1), the 0x38-byte snd_asset
// (data pointer -1), the name, then the data
bool ExtractMuzak(const fs::path &ff, std::vector<uint8_t> &asset, std::vector<uint8_t> &data)
{
    static const char kName[] = "sound\\mus\\zombie\\pentagon\\muzak_l.wav"; // includes its terminating NUL below
    const size_t nameLen = sizeof(kName);                                    // with the NUL
    std::ifstream in(ff, std::ios::binary);
    char magic[12];
    if (!in.read(magic, 12) || std::memcmp(magic, "IWff", 4) != 0)
        return false;
    z_stream z{};
    if (inflateInit(&z) != Z_OK)
        return false;
    std::vector<uint8_t> src(1 << 20), out(4 << 20), buf;
    size_t found = SIZE_MAX, need = 0;
    int ret = Z_OK;
    while (ret != Z_STREAM_END && !g_stop)
    {
        if (z.avail_in == 0)
        {
            in.read(reinterpret_cast<char *>(src.data()), (std::streamsize)src.size());
            z.avail_in = (uInt)in.gcount();
            z.next_in = src.data();
            if (!z.avail_in)
                break;
        }
        z.avail_out = (uInt)out.size();
        z.next_out = out.data();
        ret = inflate(&z, Z_NO_FLUSH);
        if (ret != Z_OK && ret != Z_STREAM_END)
            break;
        const size_t got = out.size() - z.avail_out;
        const size_t oldSize = buf.size();
        buf.insert(buf.end(), out.begin(), out.begin() + got);
        if (found == SIZE_MAX)
        {
            const size_t from = oldSize > nameLen ? oldSize - nameLen : 0;
            auto it = std::search(buf.begin() + from, buf.end(), kName, kName + nameLen);
            for (; it != buf.end(); it = std::search(it + 1, buf.end(), kName, kName + nameLen))
            {
                const size_t pos = (size_t)(it - buf.begin());
                if (pos < 0x3C)
                    continue;
                const uint8_t *a = buf.data() + pos - 0x38;
                uint32_t dataPtr, dataSize, format, channels;
                std::memcpy(&dataPtr, a + 0x34, 4);
                std::memcpy(&dataSize, a + 0x30, 4);
                std::memcpy(&format, a + 0x1C, 4);
                std::memcpy(&channels, a + 0x0C, 4);
                if (dataPtr != 0xFFFFFFFFu || !dataSize || dataSize > (64u << 20) || format > 8 || !channels || channels > 8)
                    continue;
                found = pos;
                need = pos + nameLen + dataSize;
                break;
            }
            if (found == SIZE_MAX)
            {
                // keep a little tail so a name split across chunks is still seen
                const size_t keep = std::min<size_t>(buf.size(), 0x40 + nameLen);
                buf.erase(buf.begin(), buf.end() - keep);
            }
        }
        if (found != SIZE_MAX && buf.size() >= need)
        {
            uint32_t dataSize;
            std::memcpy(&dataSize, buf.data() + found - 0x38 + 0x30, 4);
            asset.assign(buf.begin() + (found - 0x38), buf.begin() + found);
            data.assign(buf.begin() + found + nameLen, buf.begin() + found + nameLen + dataSize);
            inflateEnd(&z);
            return true;
        }
    }
    inflateEnd(&z);
    return false;
}

bool WriteWav(const fs::path &path, const std::vector<float> &pcm, int ch, unsigned rate)
{
    std::error_code ec;
    fs::create_directories(path.parent_path(), ec);
    std::ofstream f(path, std::ios::binary);
    if (!f)
        return false;
    const uint32_t dataBytes = (uint32_t)(pcm.size() * 2);
    auto put32 = [&f](uint32_t v) { f.write(reinterpret_cast<const char *>(&v), 4); };
    auto put16 = [&f](uint16_t v) { f.write(reinterpret_cast<const char *>(&v), 2); };
    f.write("RIFF", 4);
    put32(36 + dataBytes);
    f.write("WAVEfmt ", 8);
    put32(16);
    put16(1);
    put16((uint16_t)ch);
    put32(rate);
    put32(rate * ch * 2);
    put16((uint16_t)(ch * 2));
    put16(16);
    f.write("data", 4);
    put32(dataBytes);
    std::vector<int16_t> s16(pcm.size());
    for (size_t i = 0; i < pcm.size(); ++i)
        s16[i] = (int16_t)std::lround(std::clamp(pcm[i], -1.0f, 1.0f) * 32767.0f);
    f.write(reinterpret_cast<const char *>(s16.data()), (std::streamsize)(s16.size() * 2));
    return (bool)f;
}

void Work(fs::path gameDir, fs::path wav)
{
    std::error_code ec;
    if (fs::exists(wav, ec))
    {
        g_state = 2;
        return;
    }
    const fs::path ff = FindZone(gameDir);
    std::vector<uint8_t> asset, data;
    std::vector<float> pcm;
    int ch = 0;
    uint32_t frames = 0;
    uint32_t rate = 0;
    if (!ff.empty() && ExtractMuzak(ff, asset, data))
    {
        std::memcpy(&rate, asset.data() + 8, 4);
        if (BO1Snd_DecodeLoadedAsset(asset.data(), data.data(), (uint32_t)data.size(), pcm, ch, frames) && frames && rate &&
            WriteWav(wav, pcm, ch, rate))
        {
            g_state = 2;
            return;
        }
    }
    g_state = 3;
}

bool Open(const fs::path &wav)
{
    SDL_AudioSpec spec{};
    if (!SDL_LoadWAV(reinterpret_cast<const char *>(wav.u8string().c_str()), &spec, &g_wav, &g_wavLen))
        return false;
    if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO))
        return false;
    g_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (!g_stream)
    {
        SDL_free(g_wav);
        g_wav = nullptr;
        return false;
    }
    SDL_SetAudioStreamGain(g_stream, 0.0f);
    return true;
}
} // namespace

void Music_Update(const std::string &gameDir, const std::string &launcherDir, bool enabled, float volume,
                  bool gameRunning)
{
    const Uint64 now = SDL_GetTicks();
    const float dt = g_lastTick ? (float)(now - g_lastTick) / 1000.0f : 0.0f;
    g_lastTick = now;

    const bool want = enabled && !gameRunning && volume > 0.0f;
    if (!g_stream)
    {
        if (!want)
            return;
        const fs::path wav = fs::u8path(launcherDir) / "launcher_music.wav";
        if (g_state == 0)
        {
            g_state = 1;
            g_worker = std::thread(Work, fs::u8path(gameDir), wav);
            return;
        }
        if (g_state != 2)
            return;
        g_state = 4; // opened (or tried to)
        if (!Open(wav))
            return;
        g_fade = 0.0f;
    }

    if (!want)
    {
        // stop at once (the game is starting, or it was turned off) and drop what is queued so nothing plays behind it
        if (!SDL_AudioStreamDevicePaused(g_stream))
        {
            SDL_PauseAudioStreamDevice(g_stream);
            SDL_ClearAudioStream(g_stream);
        }
        g_fade = 0.0f;
        return;
    }
    if (SDL_AudioStreamDevicePaused(g_stream))
        SDL_ResumeAudioStreamDevice(g_stream);

    // loop: queue the whole track again before the last copy runs out
    if (SDL_GetAudioStreamQueued(g_stream) < (int)std::max<Uint32>(g_wavLen / 4, 384000))
        SDL_PutAudioStreamData(g_stream, g_wav, (int)g_wavLen);

    g_fade = std::min(1.0f, g_fade + dt / 1.5f);
    SDL_SetAudioStreamGain(g_stream, volume * volume * g_fade); // squared: the slider feels even
}

void Music_Shutdown()
{
    g_stop = true;
    if (g_worker.joinable())
        g_worker.join();
    if (g_stream)
        SDL_DestroyAudioStream(g_stream);
    g_stream = nullptr;
    if (g_wav)
        SDL_free(g_wav);
    g_wav = nullptr;
}
} // namespace bo1l
