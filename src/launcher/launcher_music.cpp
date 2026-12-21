#include "launcher_music.h"

#include <SDL3/SDL.h>
#include <filesystem>

namespace bo1l
{
namespace
{
SDL_AudioStream *g_stream;
Uint8 *g_wav;
Uint32 g_wavLen;
bool g_tried;
Uint64 g_lastLook;
float g_fade;        // 0..1, eases in on start and after the game closes
Uint64 g_lastTick;

bool Open(const std::string &launcherDir)
{
    std::error_code ec;
    const std::filesystem::path path = std::filesystem::u8path(launcherDir) / "launcher_music.wav";
    if (!std::filesystem::exists(path, ec))
        return false;
    SDL_AudioSpec spec{};
    if (!SDL_LoadWAV(reinterpret_cast<const char *>(path.u8string().c_str()), &spec, &g_wav, &g_wavLen))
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

void Music_Update(const std::string &launcherDir, bool enabled, float volume, bool gameRunning)
{
    const Uint64 now = SDL_GetTicks();
    const float dt = g_lastTick ? (float)(now - g_lastTick) / 1000.0f : 0.0f;
    g_lastTick = now;

    const bool want = enabled && !gameRunning && volume > 0.0f;
    if (!g_stream)
    {
        if (!want)
            return;
        // the file appears after the first match; look again every few seconds until then
        if (g_tried && now - g_lastLook < 5000)
            return;
        g_tried = true;
        g_lastLook = now;
        if (!Open(launcherDir))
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

    // loop: keep about a second of audio queued
    if (SDL_GetAudioStreamQueued(g_stream) < (int)(g_wavLen / 8) || SDL_GetAudioStreamQueued(g_stream) < 192000)
        SDL_PutAudioStreamData(g_stream, g_wav, (int)g_wavLen);

    g_fade = SDL_min(1.0f, g_fade + dt / 1.5f);
    SDL_SetAudioStreamGain(g_stream, volume * volume * g_fade); // squared: the slider feels even
}

void Music_Shutdown()
{
    if (g_stream)
        SDL_DestroyAudioStream(g_stream);
    g_stream = nullptr;
    if (g_wav)
        SDL_free(g_wav);
    g_wav = nullptr;
}
} // namespace bo1l
