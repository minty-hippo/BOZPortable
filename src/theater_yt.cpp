#include "theater_yt.h"

#include <SDL3/SDL.h>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
#include <libavutil/time.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>
}

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d9.h>
#else
#include <d3d9.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <signal.h>
#include <cerrno>
#include <unistd.h>
#endif

#include <algorithm>
#include <deque>
#include <map>
#include <cctype>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

void __cdecl Com_Printf(int channel, const char *fmt, ...);
int __cdecl Dvar_GetInt(const char *dvarName);

#ifdef __ANDROID__
// Android: no yt-dlp (it cannot run here); YouTube through Java (android/and_youtube.cpp, YouTube.java)
std::string BO1And_YtSearch(const std::string &query, int max, bool *ok);
std::string BO1And_YtProbe(const std::string &url, bool *ok);
std::string BO1And_YtDownload(const std::string &url, const std::string &outPath, const std::string &tmpDir, bool *ok);
bool BO1And_YtFetch(const std::string &url, const std::string &path);
void BO1And_YtCancel();
#endif

namespace fs = std::filesystem;

// the theater's clock, microseconds. Linux / Android: CLOCK_BOOTTIME, which keeps counting while the device sleeps
// (av_gettime_relative's CLOCK_MONOTONIC stops: a phone or handheld put to sleep mid-video came back that far behind
// the other players, for good). Windows' and macOS's monotonic clocks already count sleep
static int64_t TheaterNowUs()
{
#if defined(__linux__)
    timespec ts;
    if (clock_gettime(CLOCK_BOOTTIME, &ts) == 0)
        return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
#endif
    return av_gettime_relative();
}

namespace
{
struct YtVert
{
    float x, y, z;
    float u, v;
};

std::mutex g_mx;
std::thread g_worker;
std::atomic<bool> g_stop{ false };
std::atomic<bool> g_promptOpen{ false };
std::atomic<bool> g_netPlaying{ false };
std::atomic<int> g_skipVotes{ 0 };
std::atomic<int> g_skipNeeded{ 0 };
std::atomic<bool> g_videoReadySignaled{ false };
std::atomic<bool> g_goSignal{ false };
std::atomic<int64_t> g_goAtUs{ 0 }; // the start time on this clock (TheaterNowUs), from the host's go
std::atomic<int> g_waitReady{ 0 }, g_waitTotal{ 0 }; // players with the video ready, from the host, until the go
std::atomic<int> g_elapsedSec{ 0 };
std::atomic<int> g_remainingSec{ 0 };
std::atomic<bool> g_inBooth{ false };
std::atomic<bool> g_userMuted{ false };
std::atomic<float> g_userVolume{ 0.5f }; // the theater video starts at half volume
std::atomic<bool> g_audioEverywhere{ false };
std::atomic<bool> g_duckGameAudio{ false };

float g_screenOrigin[3] = { 0.0f, 0.0f, 0.0f };
float g_screenAngles[3] = { 0.0f, 0.0f, 0.0f };
bool g_active = false;

std::vector<uint8_t> g_frameBgra;
int g_frameW = 0;
int g_frameH = 0;
uint64_t g_frameSeq = 0;
uint64_t g_uploadedSeq = 0;
std::string g_status;
std::string g_tempFile;
std::string g_title;
std::string g_queuedText;
uint64_t g_queuedUntilMs = 0;

SDL_AudioStream *g_audioStream = nullptr;
std::mutex g_audioMx;

IDirect3DTexture9 *g_tex = nullptr;
// the screen's own shaders (a textured quad): every renderer runs them, where the fixed-function pipeline the screen
// used before isn't drawn by the Metal renderer (macOS)
IDirect3DVertexShader9 *g_vs = nullptr;
IDirect3DPixelShader9 *g_ps = nullptr;
IDirect3DVertexDeclaration9 *g_decl = nullptr;
IDirect3DDevice9 *g_shaderDev = nullptr;
int g_texW = 0;
int g_texH = 0;

void SetStatusText(const std::string &s)
{
    std::lock_guard<std::mutex> lk(g_mx);
    g_status = s;
}

void CloseAudio()
{
    std::lock_guard<std::mutex> lk(g_audioMx);
    if (g_audioStream)
    {
        SDL_DestroyAudioStream(g_audioStream);
        g_audioStream = nullptr;
    }
}

void OpenAudio()
{
    CloseAudio();
    if (!SDL_WasInit(SDL_INIT_AUDIO))
        SDL_InitSubSystem(SDL_INIT_AUDIO);
    SDL_AudioSpec spec = {};
    spec.format = SDL_AUDIO_S16;
    spec.channels = 2;
    spec.freq = 48000;
    std::lock_guard<std::mutex> lk(g_audioMx);
    g_audioStream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (g_audioStream)
        SDL_ResumeAudioStreamDevice(g_audioStream);
}

// the helper process running now (yt-dlp, its download): TheaterYT_Stop ends it, so stopping never waits on a download
std::mutex g_childMx;
#if defined(_WIN32)
HANDLE g_child = nullptr;
#else
pid_t g_child = 0;
#endif

void KillChild()
{
#ifdef __ANDROID__
    BO1And_YtCancel();
#endif
    std::lock_guard<std::mutex> lk(g_childMx);
#if defined(_WIN32)
    if (g_child)
        TerminateProcess(g_child, 1);
#else
    if (g_child != 0)
        kill(g_child, SIGKILL); // negative: the process group
#endif
}

// track: the process is the one TheaterYT_Stop ends (the video's yt-dlp); a side job (a thumbnail, a search) is not
std::string RunCapture(const std::string &cmd, int *outCode = nullptr, bool track = true)
{
    std::string out;
#if defined(_WIN32)
    SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0))
        return {};
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOA si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi = {};
    std::string line = cmd;
    if (!CreateProcessA(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
    {
        CloseHandle(rd);
        CloseHandle(wr);
        Com_Printf(14, "TheaterYT: CreateProcess failed (%lu) for: %s\n", GetLastError(), cmd.c_str());
        return {};
    }
    CloseHandle(wr);
    if (track)
    {
        std::lock_guard<std::mutex> lk(g_childMx);
        g_child = pi.hProcess;
    }
    char buf[4096];
    DWORD n = 0;
    while (ReadFile(rd, buf, sizeof(buf), &n, nullptr) && n > 0)
        out.append(buf, n);
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    if (track)
    {
        std::lock_guard<std::mutex> lk(g_childMx);
        g_child = nullptr;
    }
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    if (outCode)
        *outCode = static_cast<int>(code);
#else
    // sh -c in a child of our own (its pid, to end it on stop) with its output in a pipe
    const std::string wrapped = "PATH=\"/opt/homebrew/bin:/usr/local/bin:$PATH\"; export PATH; " + cmd + " 2>&1";
    int fds[2];
    if (pipe(fds) != 0)
        return {};
    const pid_t pid = fork();
    if (pid < 0)
    {
        close(fds[0]);
        close(fds[1]);
        return {};
    }
    if (pid == 0)
    {
        setpgid(0, 0); // its own process group: a stop ends the shell and what it started
        // stdin /dev/null, stdout and stderr the pipe, whatever the game had: started from the launcher on macOS
        // the game can have no stdin (and the pipe can then be fd 0-2), and yt-dlp (a bundled Python) refuses to
        // start without valid standard streams ("can't initialize sys standard streams")
        const int w = fcntl(fds[1], F_DUPFD, 3);
        close(fds[0]);
        close(fds[1]);
        const int devNull = open("/dev/null", O_RDONLY);
        if (devNull >= 0 && devNull != 0)
        {
            dup2(devNull, 0);
            close(devNull);
        }
        if (w >= 0)
        {
            dup2(w, 1);
            dup2(w, 2);
            close(w);
        }
        execl("/bin/sh", "sh", "-c", wrapped.c_str(), (char *)nullptr);
        _exit(127);
    }
    close(fds[1]);
    if (track)
    {
        std::lock_guard<std::mutex> lk(g_childMx);
        g_child = -pid; // the group
    }
    char buf[4096];
    ssize_t n;
    while ((n = read(fds[0], buf, sizeof(buf))) > 0 || (n < 0 && errno == EINTR))
        if (n > 0)
            out.append(buf, (size_t)n);
    close(fds[0]);
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
    {
    }
    if (track)
    {
        std::lock_guard<std::mutex> lk(g_childMx);
        g_child = 0;
    }
    if (outCode)
        *outCode = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
#endif
    return out;
}

std::string DownloadLatestYtDlp()
{
    std::error_code ec;
#if defined(_WIN32)
    char exePath[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, exePath, sizeof(exePath));
    const fs::path base = fs::path(exePath).parent_path();
    const fs::path local = base / "launcher" / "yt-dlp.exe";
    SetStatusText("Downloading latest yt-dlp...");
    fs::create_directories(local.parent_path(), ec);
    int rc = 1;
    RunCapture("powershell -NoProfile -Command \"Invoke-WebRequest -Uri "
               "'https://github.com/yt-dlp/yt-dlp/releases/latest/download/yt-dlp.exe' -OutFile '" +
                   local.string() + "'\"",
               &rc);
    if (rc == 0 && fs::exists(local, ec))
        return local.string();
    return {};
#else
    const char *home = getenv("HOME");
    const fs::path local = fs::path(home ? home : "/tmp") / ".bozportable" / "yt-dlp";
    SetStatusText("Downloading latest yt-dlp...");
    fs::create_directories(local.parent_path(), ec);
    int rc = 1;
#if defined(__APPLE__)
    const char *asset = "yt-dlp_macos";
#else
    const char *asset = "yt-dlp_linux";
#endif
    RunCapture(std::string("curl -fsSL https://github.com/yt-dlp/yt-dlp/releases/latest/download/") + asset + " -o '" +
                   local.string() + "' && chmod +x '" + local.string() + "' && (xattr -d com.apple.quarantine '" +
                   local.string() + "' 2>/dev/null || true)",
               &rc);
    if (rc == 0 && fs::exists(local, ec))
        return local.string();
    return {};
#endif
}

// yt-dlp (2025.11+) needs a JavaScript runtime for YouTube's player challenges; without one most formats are missing
// ("Requested format is not available") or refused (403). Deno is the one it looks for by default, on PATH: fetch it
// once next to yt-dlp and put that folder at the front of this process's PATH, so every yt-dlp run (any version)
// finds it.
void EnsureDenoOnPath()
{
    static std::atomic<bool> s_done{ false };
    if (s_done.exchange(true))
        return;
    // yt-dlp's output (titles) as UTF-8 through the pipe, not the console code page
#if defined(_WIN32)
    SetEnvironmentVariableA("PYTHONIOENCODING", "utf-8");
#else
    setenv("PYTHONIOENCODING", "utf-8", 1);
#endif
    std::error_code ec;
#if defined(_WIN32)
    char exePath[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, exePath, sizeof(exePath));
    const fs::path dir = fs::path(exePath).parent_path() / "launcher" / "deno";
    const fs::path deno = dir / "deno.exe";
    int rc = 1;
    if (!fs::exists(deno, ec))
    {
        RunCapture("where deno.exe", &rc);
        if (rc == 0)
            return; // already installed for this user
        SetStatusText("Downloading the JavaScript runtime for yt-dlp...");
        Com_Printf(14, "TheaterYT: fetching Deno for yt-dlp\n");
        fs::create_directories(dir, ec);
        const fs::path zip = dir / "deno.zip";
        RunCapture("powershell -NoProfile -Command \"$ProgressPreference='SilentlyContinue'; Invoke-WebRequest -Uri "
                   "'https://github.com/denoland/deno/releases/latest/download/deno-x86_64-pc-windows-msvc.zip' -OutFile '" +
                       zip.string() + "'; Expand-Archive -Force -Path '" + zip.string() + "' -DestinationPath '" + dir.string() +
                       "'\"",
                   &rc);
        fs::remove(zip, ec);
    }
    if (!fs::exists(deno, ec))
    {
        Com_Printf(14, "TheaterYT: Deno is not available; YouTube downloads may fail\n");
        return;
    }
    char cur[32767] = {};
    GetEnvironmentVariableA("PATH", cur, sizeof(cur));
    SetEnvironmentVariableA("PATH", (dir.string() + ";" + cur).c_str());
#else
    const char *home = getenv("HOME");
    const fs::path dir = fs::path(home ? home : "/tmp") / ".bozportable" / "deno";
    const fs::path deno = dir / "deno";
    int rc = 1;
    if (!fs::exists(deno, ec))
    {
        RunCapture("command -v deno", &rc);
        if (rc == 0)
            return;
        SetStatusText("Downloading the JavaScript runtime for yt-dlp...");
        Com_Printf(14, "TheaterYT: fetching Deno for yt-dlp\n");
        fs::create_directories(dir, ec);
#if defined(__APPLE__)
#if defined(__aarch64__) || defined(__arm64__)
        const char *asset = "deno-aarch64-apple-darwin.zip";
#else
        const char *asset = "deno-x86_64-apple-darwin.zip";
#endif
#elif defined(__aarch64__)
        const char *asset = "deno-aarch64-unknown-linux-gnu.zip";
#else
        const char *asset = "deno-x86_64-unknown-linux-gnu.zip";
#endif
        const std::string zip = (dir / "deno.zip").string();
        RunCapture(std::string("curl -fsSL https://github.com/denoland/deno/releases/latest/download/") + asset + " -o '" + zip +
                       "' && (unzip -oq '" + zip + "' -d '" + dir.string() + "' || python3 -m zipfile -e '" + zip + "' '" +
                       dir.string() + "') && chmod +x '" + deno.string() + "' && (xattr -d com.apple.quarantine '" +
                       deno.string() + "' 2>/dev/null || true)",
                   &rc);
        fs::remove(dir / "deno.zip", ec);
    }
    if (!fs::exists(deno, ec))
    {
        Com_Printf(14, "TheaterYT: Deno is not available; YouTube downloads may fail\n");
        return;
    }
    const char *cur = getenv("PATH");
    setenv("PATH", (dir.string() + ":" + (cur ? cur : "/usr/bin:/bin")).c_str(), 1);
#endif
    Com_Printf(14, "TheaterYT: using Deno at %s\n", deno.string().c_str());
}

std::string FindOrFetchYtDlp()
{
    EnsureDenoOnPath();
    std::error_code ec;
#if defined(_WIN32)
    char exePath[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, exePath, sizeof(exePath));
    const fs::path base = fs::path(exePath).parent_path();
    const fs::path local = base / "launcher" / "yt-dlp.exe";
    if (fs::exists(local, ec))
        return local.string();
    if (fs::exists(base / "yt-dlp.exe", ec))
        return (base / "yt-dlp.exe").string();
    int rc = 1;
    RunCapture("where yt-dlp.exe", &rc);
    if (rc == 0)
        return "yt-dlp.exe";
    return DownloadLatestYtDlp();
#else
    const char *home = getenv("HOME");
    const fs::path local = fs::path(home ? home : "/tmp") / ".bozportable" / "yt-dlp";
    if (fs::exists(local, ec))
        return local.string();
    int rc = 1;
    RunCapture("command -v yt-dlp", &rc);
    if (rc == 0)
        return "yt-dlp";
    return DownloadLatestYtDlp();
#endif
}

std::string ExtractHttpLine(const std::string &out)
{
    size_t pos = 0;
    while (pos < out.size())
    {
        size_t nl = out.find_first_of("\r\n", pos);
        if (nl == std::string::npos)
            nl = out.size();
        const std::string line = out.substr(pos, nl - pos);
        if (line.rfind("http://", 0) == 0 || line.rfind("https://", 0) == 0)
            return line;
        pos = nl + 1;
    }
    return {};
}

// Joins a video-only and an audio-only download into one .mp4 (stream copy, no re-encode) with the FFmpeg libraries
// the game ships: players have no ffmpeg.exe for yt-dlp to merge with.
bool RemuxVideoAudio(const fs::path &videoPath, const fs::path &audioPath, const fs::path &outPath)
{
    AVFormatContext *in[2] = {}, *outFmt = nullptr;
    int map[2] = { -1, -1 }; // the stream each input contributes, and its output index
    int outIdx[2] = { -1, -1 };
    bool ok = false;
    const std::string paths[2] = { videoPath.string(), audioPath.string() };
    const AVMediaType kinds[2] = { AVMEDIA_TYPE_VIDEO, AVMEDIA_TYPE_AUDIO };
    AVPacket *pkt = nullptr;
    do
    {
        bool opened = true;
        for (int i = 0; i < 2 && opened; ++i)
        {
            opened = avformat_open_input(&in[i], paths[i].c_str(), nullptr, nullptr) == 0
                     && avformat_find_stream_info(in[i], nullptr) >= 0;
            if (opened)
                map[i] = av_find_best_stream(in[i], kinds[i], -1, -1, nullptr, 0);
            opened = opened && map[i] >= 0;
        }
        if (!opened)
            break;
        if (avformat_alloc_output_context2(&outFmt, nullptr, "mp4", outPath.string().c_str()) < 0 || !outFmt)
            break;
        bool streams = true;
        for (int i = 0; i < 2 && streams; ++i)
        {
            AVStream *st = avformat_new_stream(outFmt, nullptr);
            streams = st && avcodec_parameters_copy(st->codecpar, in[i]->streams[map[i]]->codecpar) >= 0;
            if (streams)
            {
                st->codecpar->codec_tag = 0;
                st->time_base = in[i]->streams[map[i]]->time_base;
                outIdx[i] = st->index;
            }
        }
        if (!streams)
            break;
        if (!(outFmt->oformat->flags & AVFMT_NOFILE) && avio_open(&outFmt->pb, outPath.string().c_str(), AVIO_FLAG_WRITE) < 0)
            break;
        if (avformat_write_header(outFmt, nullptr) < 0)
            break;
        pkt = av_packet_alloc();
        // interleave by time: read from whichever input is behind
        bool done[2] = { false, false };
        double last[2] = { 0.0, 0.0 };
        bool failed = false;
        while ((!done[0] || !done[1]) && !failed && !g_stop)
        {
            const int i = done[0] ? 1 : done[1] ? 0 : (last[0] <= last[1] ? 0 : 1);
            const int r = av_read_frame(in[i], pkt);
            if (r < 0)
            {
                done[i] = true;
                continue;
            }
            if (pkt->stream_index != map[i])
            {
                av_packet_unref(pkt);
                continue;
            }
            const AVRational tbIn = in[i]->streams[map[i]]->time_base;
            if (pkt->pts != AV_NOPTS_VALUE)
                last[i] = pkt->pts * av_q2d(tbIn);
            av_packet_rescale_ts(pkt, tbIn, outFmt->streams[outIdx[i]]->time_base);
            pkt->stream_index = outIdx[i];
            pkt->pos = -1;
            failed = av_interleaved_write_frame(outFmt, pkt) < 0;
            av_packet_unref(pkt);
        }
        ok = !failed && !g_stop && av_write_trailer(outFmt) == 0;
    } while (false);
    av_packet_free(&pkt);
    if (outFmt)
    {
        if (!(outFmt->oformat->flags & AVFMT_NOFILE) && outFmt->pb)
            avio_closep(&outFmt->pb);
        avformat_free_context(outFmt);
    }
    for (AVFormatContext *&c : in)
        if (c)
            avformat_close_input(&c);
    return ok;
}

// One video to outPath (an .mp4 with picture and sound), trying in turn:
//  1. a single file that already has both (format 18 / a combined one, as before)
//  2. the same through the Safari web client, which still lists combined (HLS) formats when the others don't
//  3. the best video-only and audio-only formats, joined here (RemuxVideoAudio)
// YouTube increasingly serves only separate streams to some clients ("Requested format is not available").
bool DownloadVideo(const std::string &ytdlp, const std::string &url, const fs::path &outPath, unsigned long procId,
                   std::string &out)
{
    std::error_code ec;
    // warnings stay in the output: when every attempt fails, the cause (a missing JS runtime, say) is in the log
    const std::string common = " --no-update --no-playlist --force-overwrites";
    const std::string combined = " -f \"18/b[vcodec!=none][acodec!=none][height<=480]/b[vcodec!=none][acodec!=none]/b\"";
    auto run = [&](const std::string &extra, const fs::path &to) {
        fs::remove(to, ec);
        int rc = 1;
        out = RunCapture("\"" + ytdlp + "\"" + common + extra + " -o \"" + to.string() + "\" -- \"" + url + "\"", &rc);
        return rc == 0 && fs::exists(to, ec) && fs::file_size(to, ec) > 0;
    };
    // the last "ERROR:" line of a failed attempt, for the log
    auto lastError = [&]() {
        std::string e;
        size_t pos = out.rfind("ERROR:");
        if (pos != std::string::npos)
            e = out.substr(pos, out.find_first_of("\r\n", pos) - pos);
        if (e.empty())
            e = "failed";
        // and yt-dlp's first warning (a missing JavaScript runtime shows here), once per download
        static thread_local std::string s_lastWarn;
        const size_t w = out.find("WARNING:");
        if (w != std::string::npos)
        {
            const std::string warn = out.substr(w, out.find_first_of("\r\n", w) - w);
            if (warn != s_lastWarn)
            {
                s_lastWarn = warn;
                e += " | " + warn;
            }
        }
        return e;
    };
    // YouTube clients to ask, in turn: yt-dlp's default choice first, then ones whose streams download without the
    // proof-of-origin token newer yt-dlp versions' default clients need (an "HTTP Error 403: Forbidden" on the stream:
    // a joiner's yt-dlp asked through "visionos"). HLS (m3u8) formats are preferred where a client has them.
    static const char *kClients[] = { "", "web_safari", "tv", "android_vr", "mweb", "web_embedded" };
    const std::string hlsFirst = " -f \"b[protocol^=m3u8][vcodec!=none][acodec!=none][height<=480]/"
                                 "b[protocol^=m3u8][vcodec!=none][acodec!=none]/18/b[vcodec!=none][acodec!=none][height<=480]/"
                                 "b[vcodec!=none][acodec!=none]/b\"";
    auto clientArg = [](const char *client) {
        return client[0] ? std::string(" --extractor-args \"youtube:player_client=") + client + "\"" : std::string();
    };
    // test: +set bo1_yt_dlstep 2 or 3 starts at that step (2: the other clients, 3: separate streams)
    const int firstStep = Dvar_GetInt("bo1_yt_dlstep");
    for (size_t c = 0; c < sizeof(kClients) / sizeof(kClients[0]) && !g_stop; ++c)
    {
        if ((c == 0 && firstStep > 1) || (c > 0 && firstStep > 2))
            continue;
        if (run(clientArg(kClients[c]) + (c == 0 ? combined : hlsFirst), outPath))
        {
            if (c > 0)
                Com_Printf(14, "TheaterYT: downloaded through the %s client\n", kClients[c]);
            return true;
        }
        Com_Printf(14, "TheaterYT: %s client: %s\n", kClients[c][0] ? kClients[c] : "default", lastError().c_str());
    }
    if (g_stop)
        return false;
    Com_Printf(14, "TheaterYT: downloading video and audio separately to join them\n");
    const fs::path tmp = outPath.parent_path();
    const fs::path vPath = tmp / ("boz_theater_v_" + std::to_string(procId) + ".bin");
    const fs::path aPath = tmp / ("boz_theater_a_" + std::to_string(procId) + ".bin");
    bool ok = false;
    for (const char *client : { "", "web_safari", "tv", "android_vr" })
    {
        if (g_stop)
            break;
        ok = run(clientArg(client) + " -f \"bv*[height<=480][vcodec^=avc1]/bv*[height<=480][vcodec!=none]/bv*[vcodec!=none]/bv*\"",
                 vPath) && !g_stop &&
             run(clientArg(client) + " -f \"ba[ext=m4a]/ba[acodec!=none]/ba/b\"", aPath) && !g_stop;
        if (ok)
            break;
        Com_Printf(14, "TheaterYT: separate streams, %s client: %s\n", client[0] ? client : "default", lastError().c_str());
    }
    if (ok)
    {
        SetStatusText("Preparing YouTube video...");
        fs::remove(outPath, ec);
        ok = RemuxVideoAudio(vPath, aPath, outPath);
        if (!ok)
            out = "joining the video and audio failed";
    }
    fs::remove(vPath, ec);
    fs::remove(aPath, ec);
    return ok && fs::exists(outPath, ec);
}

std::string ResolveStreamUrl(const std::string &url)
{
    // the URL came from another player (through the host): only a YouTube link, never a local path or another protocol
    if (!TheaterYT_UrlAllowed(url.c_str()))
    {
        Com_Printf(14, "TheaterYT: refused a URL that is not a plain YouTube link\n");
        return {};
    }
#ifdef __ANDROID__
    {
        std::error_code aec;
        const fs::path tmp = fs::temp_directory_path(aec);
        const fs::path outPath = tmp / "boz_theater_video.mp4";
        fs::remove(outPath, aec);
        SetStatusText("Downloading YouTube video...");
        bool ok = false;
        const std::string r = BO1And_YtDownload(url, outPath.string(), tmp.string(), &ok);
        if (g_stop || !ok)
        {
            if (!g_stop)
                Com_Printf(14, "TheaterYT: the download failed (see logcat)\n");
            return {};
        }
        if (r.rfind("SPLIT\n", 0) == 0)
        {
            const size_t a = r.find('\n', 6);
            const std::string v = r.substr(6, a - 6), au = a == std::string::npos ? std::string() : r.substr(a + 1);
            SetStatusText("Preparing YouTube video...");
            const bool joined = RemuxVideoAudio(v, au, outPath);
            fs::remove(v, aec);
            fs::remove(au, aec);
            if (!joined)
            {
                Com_Printf(14, "TheaterYT: joining the video and audio failed\n");
                return {};
            }
        }
        {
            std::lock_guard<std::mutex> lk(g_mx);
            g_tempFile = outPath.string();
        }
        Com_Printf(14, "TheaterYT: downloaded (%llu KB)\n", (unsigned long long)(fs::file_size(outPath, aec) / 1024));
        return outPath.string();
    }
#endif
    std::string ytdlp = FindOrFetchYtDlp();
    if (ytdlp.empty())
        return {};
    std::error_code ec;
#if defined(_WIN32)
    const unsigned long procId = GetCurrentProcessId();
#else
    const unsigned long procId = (unsigned long)getpid();
#endif
    const fs::path outPath = fs::temp_directory_path(ec) / ("boz_theater_video_" + std::to_string(procId) + ".mp4");
    fs::remove(outPath, ec);
    SetStatusText("Downloading YouTube video...");
    Com_Printf(14, "TheaterYT: downloading with %s\n", ytdlp.c_str());
    std::string out;
    bool ok = DownloadVideo(ytdlp, url, outPath, procId, out);
    if (!ok && !g_stop)
    {
        Com_Printf(14, "TheaterYT: yt-dlp download failed, updating yt-dlp and retrying...\n");
        const std::string updated = DownloadLatestYtDlp();
        if (!updated.empty())
        {
            SetStatusText("Downloading YouTube video...");
            ok = DownloadVideo(updated, url, outPath, procId, out);
        }
    }
    if (g_stop)
        return {};
    if (!ok)
    {
        Com_Printf(14, "TheaterYT: yt-dlp download failed: %s\n", out.c_str());
        return {};
    }
    {
        std::lock_guard<std::mutex> lk(g_mx);
        g_tempFile = outPath.string();
    }
    Com_Printf(14, "TheaterYT: downloaded (%llu KB)\n", (unsigned long long)(fs::file_size(outPath, ec) / 1024));
    return outPath.string();
}

void DecodeWorker(std::string url)
{
    const std::string streamUrl = ResolveStreamUrl(url);
    if (g_stop)
        return;
    if (streamUrl.empty())
    {
        SetStatusText("Could not resolve YouTube URL (check yt-dlp / network).");
        g_videoReadySignaled = true;
        return;
    }

    SetStatusText("Connecting to video stream...");
    AVDictionary *opts = nullptr;
    av_dict_set(&opts, "reconnect", "1", 0);
    av_dict_set(&opts, "reconnect_streamed", "1", 0);
    av_dict_set(&opts, "reconnect_delay_max", "5", 0);

    AVFormatContext *fmt = nullptr;
    const int openRc = avformat_open_input(&fmt, streamUrl.c_str(), nullptr, &opts);
    if (openRc < 0)
    {
        char errBuf[128] = {};
        av_strerror(openRc, errBuf, sizeof(errBuf));
        av_dict_free(&opts);
        Com_Printf(14, "TheaterYT: avformat_open_input failed (%s) for %s\n", errBuf, streamUrl.c_str());
        SetStatusText("Failed to open video stream.");
        g_videoReadySignaled = true; // not playing here, but the others need not wait for us
        return;
    }
    av_dict_free(&opts);

    if (avformat_find_stream_info(fmt, nullptr) < 0)
    {
        avformat_close_input(&fmt);
        SetStatusText("Failed to probe video stream.");
        g_videoReadySignaled = true; // not playing here, but the others need not wait for us
        return;
    }

    const int vIdx = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    const int aIdx = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (vIdx < 0)
    {
        avformat_close_input(&fmt);
        SetStatusText("No video track found.");
        g_videoReadySignaled = true; // not playing here, but the others need not wait for us
        return;
    }

    AVCodecContext *vCtx = avcodec_alloc_context3(avcodec_find_decoder(fmt->streams[vIdx]->codecpar->codec_id));
    avcodec_parameters_to_context(vCtx, fmt->streams[vIdx]->codecpar);
    if (avcodec_open2(vCtx, vCtx->codec, nullptr) < 0)
    {
        avcodec_free_context(&vCtx);
        avformat_close_input(&fmt);
        SetStatusText("Video codec init failed.");
        g_videoReadySignaled = true; // not playing here, but the others need not wait for us
        return;
    }

    AVCodecContext *aCtx = nullptr;
    SwrContext *swr = nullptr;
    if (aIdx >= 0)
    {
        const AVCodec *ac = avcodec_find_decoder(fmt->streams[aIdx]->codecpar->codec_id);
        if (ac)
        {
            aCtx = avcodec_alloc_context3(ac);
            avcodec_parameters_to_context(aCtx, fmt->streams[aIdx]->codecpar);
            if (avcodec_open2(aCtx, ac, nullptr) == 0)
            {
                AVChannelLayout outLayout = AV_CHANNEL_LAYOUT_STEREO;
                swr_alloc_set_opts2(&swr, &outLayout, AV_SAMPLE_FMT_S16, 48000, &aCtx->ch_layout, aCtx->sample_fmt,
                                    aCtx->sample_rate, 0, nullptr);
                if (swr)
                    swr_init(swr);
                OpenAudio();
            }
            else
            {
                avcodec_free_context(&aCtx);
            }
        }
    }

    const int targetW = std::min(vCtx->width, 1280);
    const int targetH = vCtx->width > 0 ? std::max(1, (vCtx->height * targetW) / vCtx->width) : 720;
    SwsContext *sws = sws_getContext(vCtx->width, vCtx->height, vCtx->pix_fmt, targetW, targetH, AV_PIX_FMT_BGRA,
                                     SWS_BILINEAR, nullptr, nullptr, nullptr);

    AVPacket *pkt = av_packet_alloc();
    AVFrame *frm = av_frame_alloc();
    std::vector<uint8_t> tmpBgra(static_cast<size_t>(targetW) * static_cast<size_t>(targetH) * 4);
    int64_t startUs = -1;
    const AVRational vTb = fmt->streams[vIdx]->time_base;
    // the picture's and sound's times measured from the file's start (a file whose first time isn't 0, as some
    // remuxed or HLS ones are, started that much late on one player and not on another)
    const int64_t fileStartUs = fmt->start_time != AV_NOPTS_VALUE ? fmt->start_time : 0;
    const int64_t totalDurUs = (fmt->duration > 0 && fmt->duration != AV_NOPTS_VALUE) ? fmt->duration : 0;

    SetStatusText("Waiting for other players...");
    Com_Printf(14, "TheaterYT: ready, waiting for the host's go\n");
    g_videoReadySignaled = true;
    // until the host's start time (it can be a moment ahead: everyone begins together)
    while (!g_stop && (!g_goSignal.load() || TheaterNowUs() < g_goAtUs.load()))
    {
        if (g_goSignal.load())
            SetStatusText("Starting...");
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    if (g_stop)
    {
        av_frame_free(&frm);
        av_packet_free(&pkt);
        if (sws) sws_freeContext(sws);
        if (swr) swr_free(&swr);
        if (aCtx) avcodec_free_context(&aCtx);
        avcodec_free_context(&vCtx);
        avformat_close_input(&fmt);
        CloseAudio();
        return;
    }

    // ready after the host's go (a slow download): join the others where they are, not from the start
    const AVRational aTb = aIdx >= 0 ? fmt->streams[aIdx]->time_base : AVRational{ 1, 1000000 };
    bool catchingUp = false;
    {
        const int64_t goAt = g_goAtUs.load();
        const int64_t lateUs = goAt > 0 ? TheaterNowUs() - goAt : 0;
        if (goAt > 0)
        {
            startUs = goAt; // the clock counts from the start time, the same moment for everyone
            catchingUp = lateUs > 0; // sound from before now is skipped, so it lines up with the picture
        }
        if (lateUs > 1000000)
        {
            if (totalDurUs > 0 && lateUs >= totalDurUs)
            {
                Com_Printf(14, "TheaterYT: ready %.1f s after the go: the video is already over here\n", lateUs / 1e6);
                av_frame_free(&frm);
                av_packet_free(&pkt);
                if (sws) sws_freeContext(sws);
                if (swr) swr_free(&swr);
                if (aCtx) avcodec_free_context(&aCtx);
                avcodec_free_context(&vCtx);
                avformat_close_input(&fmt);
                CloseAudio();
                return;
            }
            Com_Printf(14, "TheaterYT: ready %.1f s after the go: joining at that point\n", lateUs / 1e6);
            const int64_t base = fmt->start_time != AV_NOPTS_VALUE ? fmt->start_time : 0;
            av_seek_frame(fmt, -1, base + lateUs, AVSEEK_FLAG_BACKWARD);
            avcodec_flush_buffers(vCtx);
            if (aCtx)
                avcodec_flush_buffers(aCtx);
            startUs = goAt; // the clock counts from the go, as everyone else's
            catchingUp = true;
        }
    }

    auto getClockUs = [&]() -> int64_t {
        if (startUs < 0)
            startUs = TheaterNowUs();
        const int64_t nowUs = TheaterNowUs() - startUs;
        g_elapsedSec = static_cast<int>(nowUs / 1000000LL);
        if (totalDurUs > 0)
            g_remainingSec = static_cast<int>(std::max<int64_t>(0, (totalDurUs - nowUs) / 1000000LL));
        else
            g_remainingSec = 0;
        return nowUs;
    };

    SetStatusText("");
    while (!g_stop && av_read_frame(fmt, pkt) >= 0)
    {
        if (pkt->stream_index == vIdx)
        {
            if (avcodec_send_packet(vCtx, pkt) == 0)
            {
                while (!g_stop && avcodec_receive_frame(vCtx, frm) == 0)
                {
                    int64_t ptsUs = -1;
                    if (frm->pts != AV_NOPTS_VALUE)
                        ptsUs = av_rescale_q(frm->pts, vTb, { 1, 1000000 }) - fileStartUs;
                    if (ptsUs >= 0)
                    {
                        // far behind the clock (this player's game stalled, or was in the background, while the
                        // others played on): the picture skips ahead by itself (late frames are dropped), and the
                        // sound queued meanwhile is thrown away and lined up again with the picture
                        if (ptsUs < getClockUs() - 500000 && !catchingUp)
                        {
                            Com_Printf(14, "TheaterYT: %.1f s behind the others' point: catching up\n",
                                       (getClockUs() - ptsUs) / 1e6);
                            catchingUp = true;
                            std::lock_guard<std::mutex> lk(g_audioMx);
                            if (g_audioStream)
                                SDL_ClearAudioStream(g_audioStream);
                        }
                        while (!g_stop && ptsUs > getClockUs() + 5000)
                        {
                            const int64_t diffMs = (ptsUs - getClockUs()) / 1000;
                            std::this_thread::sleep_for(std::chrono::milliseconds(std::clamp<int64_t>(diffMs, 1, 15)));
                        }
                        if (ptsUs < getClockUs() - 80000)
                            continue;
                    }
                    else
                    {
                        getClockUs();
                    }
                    uint8_t *dstSlice[4] = { tmpBgra.data(), nullptr, nullptr, nullptr };
                    int dstStride[4] = { targetW * 4, 0, 0, 0 };
                    sws_scale(sws, frm->data, frm->linesize, 0, vCtx->height, dstSlice, dstStride);
                    {
                        std::lock_guard<std::mutex> lk(g_mx);
                        g_frameW = targetW;
                        g_frameH = targetH;
                        g_frameBgra = tmpBgra;
                        ++g_frameSeq;
                    }
                }
            }
        }
        else if (pkt->stream_index == aIdx && aCtx && swr)
        {
            if (avcodec_send_packet(aCtx, pkt) == 0)
            {
                while (!g_stop && avcodec_receive_frame(aCtx, frm) == 0)
                {
                    // joining late: the sound from before the others' point is skipped (the seek lands on a keyframe
                    // before it)
                    int64_t padUs = 0;
                    if (catchingUp && frm->pts != AV_NOPTS_VALUE)
                    {
                        const int64_t aUs = av_rescale_q(frm->pts, aTb, { 1, 1000000 }) - fileStartUs;
                        if (aUs < getClockUs() - 40000)
                            continue;
                        catchingUp = false;
                        // the first sound after catching up starts at its own time: silence until then
                        padUs = std::min<int64_t>(aUs - getClockUs(), 2000000);
                    }
                    const int outSamples = swr_get_out_samples(swr, frm->nb_samples);
                    std::vector<int16_t> pcm(static_cast<size_t>(outSamples) * 2);
                    uint8_t *outPtr[1] = { reinterpret_cast<uint8_t *>(pcm.data()) };
                    const int got = swr_convert(swr, outPtr, outSamples, const_cast<const uint8_t **>(frm->data), frm->nb_samples);
                    if (got > 0)
                    {
                        std::lock_guard<std::mutex> lk(g_audioMx);
                        if (g_audioStream)
                        {
                            // more than 3 s of sound waiting: the device stopped playing it (Android pauses the sound
                            // in the background) while the picture went on. Thrown away; it lines up again
                            if (SDL_GetAudioStreamQueued(g_audioStream) > 48000 * 4 * 3)
                            {
                                SDL_ClearAudioStream(g_audioStream);
                                Com_Printf(14, "TheaterYT: the sound device stopped playing (in the background?): its "
                                               "queued sound thrown away, lined up again\n");
                                catchingUp = true;
                                continue;
                            }
                            if (padUs > 1000)
                            {
                                std::vector<int16_t> silence(static_cast<size_t>(padUs * 48 / 1000) * 2, 0);
                                SDL_PutAudioStreamData(g_audioStream, silence.data(), (int)(silence.size() * sizeof(int16_t)));
                            }
                            SDL_PutAudioStreamData(g_audioStream, pcm.data(), got * 2 * sizeof(int16_t));
                        }
                    }
                }
            }
        }
        av_packet_unref(pkt);
    }

    av_frame_free(&frm);
    av_packet_free(&pkt);
    if (sws)
        sws_freeContext(sws);
    if (swr)
        swr_free(&swr);
    if (aCtx)
        avcodec_free_context(&aCtx);
    avcodec_free_context(&vCtx);
    avformat_close_input(&fmt);
    CloseAudio();
}

void AnglesToAxes(const float ang[3], float fwd[3], float right[3], float up[3])
{
    const float deg2rad = 3.14159265358979323846f / 180.0f;
    const float sp = std::sin(ang[0] * deg2rad), cp = std::cos(ang[0] * deg2rad);
    const float sy = std::sin(ang[1] * deg2rad), cy = std::cos(ang[1] * deg2rad);
    const float sr = std::sin(ang[2] * deg2rad), cr = std::cos(ang[2] * deg2rad);
    fwd[0] = cp * cy;
    fwd[1] = cp * sy;
    fwd[2] = -sp;
    right[0] = (-1.0f * sr * sp * cy + -1.0f * cr * -sy);
    right[1] = (-1.0f * sr * sp * sy + -1.0f * cr * cy);
    right[2] = -1.0f * sr * cp;
    up[0] = (cr * sp * cy + -sr * -sy);
    up[1] = (cr * sp * sy + -sr * cy);
    up[2] = cr * cp;
}
} // namespace

static void ReleaseScreenShaders()
{
    if (g_vs)
        g_vs->Release();
    if (g_ps)
        g_ps->Release();
    if (g_decl)
        g_decl->Release();
    g_vs = nullptr;
    g_ps = nullptr;
    g_decl = nullptr;
    g_shaderDev = nullptr;
}

// vs_3_0: o0 = position * c0..c3 (the view-projection, transposed), o1 = texcoord
// ps_3_0: oC0 = tex2D(s0, texcoord)
// (D3D9 shader bytecode by hand: there's no shader compiler on every platform)
static_assert(sizeof(DWORD) == 4, "D3D9 shader bytecode is 32-bit tokens");
static const uint32_t kScreenVS[] = {
    0xFFFE0300,                                     // vs_3_0
    0x0200001F, 0x80000000, 0x900F0000,             // dcl_position v0
    0x0200001F, 0x80000005, 0x900F0001,             // dcl_texcoord v1
    0x0200001F, 0x80000000, 0xE00F0000,             // dcl_position o0
    0x0200001F, 0x80000005, 0xE00F0001,             // dcl_texcoord o1
    0x03000014, 0xE00F0000, 0x90E40000, 0xA0E40000, // m4x4 o0, v0, c0
    0x02000001, 0xE00F0001, 0x90E40001,             // mov o1, v1
    0x0000FFFF,                                     // end
};
static const uint32_t kScreenPS[] = {
    0xFFFF0300,                                     // ps_3_0
    0x0200001F, 0x80000005, 0x900F0000,             // dcl_texcoord v0
    0x0200001F, 0x90000000, 0xA00F0800,             // dcl_2d s0
    0x03000042, 0x800F0000, 0x90E40000, 0xA0E40800, // texld r0, v0, s0
    0x02000001, 0x800F0800, 0x80E40000,             // mov oC0, r0
    0x0000FFFF,                                     // end
};

static bool EnsureScreenShaders(IDirect3DDevice9 *dev)
{
    if (g_shaderDev != dev)
    {
        // another device (a renderer restart): the old objects went with it
        g_vs = nullptr;
        g_ps = nullptr;
        g_decl = nullptr;
        g_shaderDev = dev;
    }
    if (!g_vs && FAILED(dev->CreateVertexShader(reinterpret_cast<const DWORD *>(kScreenVS), &g_vs)))
        g_vs = nullptr;
    if (!g_ps && FAILED(dev->CreatePixelShader(reinterpret_cast<const DWORD *>(kScreenPS), &g_ps)))
        g_ps = nullptr;
    if (!g_decl)
    {
        static const D3DVERTEXELEMENT9 kElems[] = {
            { 0, 0, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
            { 0, 12, D3DDECLTYPE_FLOAT2, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
            D3DDECL_END(),
        };
        if (FAILED(dev->CreateVertexDeclaration(kElems, &g_decl)))
            g_decl = nullptr;
    }
    return g_vs && g_ps && g_decl;
}

void TheaterYT_Init() {}

void TheaterYT_Stop()
{
    g_stop = true;
    KillChild();
    if (g_worker.joinable())
        g_worker.join();
    CloseAudio();
    {
        std::lock_guard<std::mutex> lk(g_mx);
        g_active = false;
        g_frameBgra.clear();
        g_frameW = 0;
        g_frameH = 0;
        g_frameSeq = 0;
        g_uploadedSeq = 0;
        g_status.clear();
        g_title.clear();
        if (!g_tempFile.empty())
        {
            std::error_code ec;
            fs::remove(g_tempFile, ec);
            g_tempFile.clear();
        }
    }
    if (g_tex)
    {
        g_tex->Release();
        g_tex = nullptr;
        g_texW = 0;
        g_texH = 0;
    }
    ReleaseScreenShaders();
    extern void Lin_AudioSetMasterGain(float gain);
    Lin_AudioSetMasterGain(1.0f);
}

void TheaterYT_Shutdown()
{
    TheaterYT_Stop();
    g_promptOpen = false;
}

bool TheaterYT_UrlAllowed(const char *url)
{
    if (!url)
        return false;
    const size_t len = strlen(url);
    if (len < 12 || len > 300 || strncmp(url, "https://", 8) != 0)
        return false;
    for (size_t i = 0; i < len; ++i)
    {
        const char c = url[i];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' ||
                        c == '_' || c == '.' || c == '/' || c == '?' || c == '=' || c == '&' || c == ':' || c == '%' ||
                        c == '#' || c == '~';
        if (!ok)
            return false;
    }
    // the host part, up to the first '/', '?' or '#', exactly one of the YouTube hosts (no user info, no other port)
    const char *host = url + 8;
    size_t hl = strcspn(host, "/?#");
    std::string h(host, hl);
    for (char &c : h)
        c = (char)tolower((unsigned char)c);
    static const char *kHosts[] = { "youtube.com", "www.youtube.com", "m.youtube.com", "music.youtube.com", "youtu.be" };
    for (const char *k : kHosts)
        if (h == k)
            return true;
    return false;
}

void TheaterYT_PlayUrl(const float origin[3], const float angles[3], const char *url, const char *title)
{
    if (!url || !*url)
        return;
    if (!TheaterYT_UrlAllowed(url))
    {
        std::string shown;
        for (const char *c = url; *c && shown.size() < 120; ++c)
            shown += (*c >= 0x20 && *c < 0x7F) ? *c : '?';
        Com_Printf(14, "TheaterYT: the host sent a URL that is not a plain YouTube link; not playing it: [%s]\n", shown.c_str());
        return;
    }
    TheaterYT_Stop();
    {
        std::lock_guard<std::mutex> lk(g_mx);
        std::memcpy(g_screenOrigin, origin, sizeof(g_screenOrigin));
        std::memcpy(g_screenAngles, angles, sizeof(g_screenAngles));
        g_active = true;
        g_title = (title && *title) ? title : url;
    }
    g_videoReadySignaled = false;
    g_goSignal = false;
    g_goAtUs = 0;
    g_waitReady = 0;
    g_waitTotal = 0;
    g_stop = false;
    Com_Printf(14, "TheaterYT: playing %s\n", url);
    g_worker = std::thread(DecodeWorker, std::string(url));
}

void TheaterYT_UpdateAudio(const float listenerPos[3], float masterVol, bool paused)
{
    extern void Lin_AudioSetMasterGain(float gain);
    const float desiredGameGain = paused ? 1.0f : TheaterYT_GameAudioScale();
    static float s_lastGameGain = -1.0f;
    if (desiredGameGain != s_lastGameGain)
    {
        s_lastGameGain = desiredGameGain;
        Lin_AudioSetMasterGain(desiredGameGain);
    }

    std::lock_guard<std::mutex> lk(g_audioMx);
    if (!g_audioStream)
        return;
    if (paused)
    {
        SDL_SetAudioStreamGain(g_audioStream, 0.0f);
        return;
    }
    float origin[3];
    bool active = false;
    {
        std::lock_guard<std::mutex> lk2(g_mx);
        active = g_active;
        std::memcpy(origin, g_screenOrigin, sizeof(origin));
    }
    if (!active)
        return;
    float atten = 1.0f;
    if (!g_audioEverywhere.load())
    {
        const float dx = listenerPos[0] - origin[0];
        const float dy = listenerPos[1] - origin[1];
        const float dz = listenerPos[2] - origin[2];
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        atten = std::clamp(1.0f - (dist - 1100.0f) / 2200.0f, 0.25f, 1.0f);
    }
    const float userGain = g_userMuted.load() ? 0.0f : g_userVolume.load();
    SDL_SetAudioStreamGain(g_audioStream, 2.2f * std::clamp(masterVol, 0.0f, 1.0f) * atten * userGain);
}

// the theater screen's picture area relative to struct_theater_screen (Kino), in map units
// the movie_screen fabric measured with traces (bo1_yt_screenscan): about 640 x 296 units, centered on the struct
static constexpr float kScreenHalfW = 319.0f, kScreenHalfH = 147.0f;
static constexpr float kScreenOffF = 2.0f, kScreenOffR = -1.0f, kScreenOffU = 0.0f;

void TheaterYT_Render3D(IDirect3DDevice9 *dev, const float viewMatrix[16], const float projMatrix[16])
{
    if (!dev || !viewMatrix || !projMatrix)
        return;

    std::vector<uint8_t> pixels;
    int w = 0, h = 0;
    uint64_t seq = 0;
    float origin[3], angles[3];
    {
        std::lock_guard<std::mutex> lk(g_mx);
        if (!g_active || g_frameW <= 0 || g_frameH <= 0 || g_frameBgra.empty())
            return;
        w = g_frameW;
        h = g_frameH;
        seq = g_frameSeq;
        std::memcpy(origin, g_screenOrigin, sizeof(origin));
        std::memcpy(angles, g_screenAngles, sizeof(angles));
        if (seq != g_uploadedSeq)
            pixels = g_frameBgra;
    }

    if (g_tex && (g_texW != w || g_texH != h))
    {
        g_tex->Release();
        g_tex = nullptr;
    }
    if (!g_tex)
    {
        if (FAILED(dev->CreateTexture(w, h, 1, D3DUSAGE_DYNAMIC, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &g_tex, nullptr)))
            return;
        g_texW = w;
        g_texH = h;
    }
    if (!pixels.empty())
    {
        D3DLOCKED_RECT lr = {};
        if (SUCCEEDED(g_tex->LockRect(0, &lr, nullptr, D3DLOCK_DISCARD)))
        {
            const uint8_t *src = pixels.data();
            uint8_t *dst = static_cast<uint8_t *>(lr.pBits);
            for (int y = 0; y < h; ++y)
                std::memcpy(dst + y * lr.Pitch, src + y * w * 4, static_cast<size_t>(w) * 4);
            g_tex->UnlockRect(0);
            std::lock_guard<std::mutex> lk(g_mx);
            g_uploadedSeq = seq;
        }
    }

    float fwd[3], right[3], up[3];
    AnglesToAxes(angles, fwd, right, up);
    // the projected picture's box on the screen (measured against the map's own reel projection), the video fitted
    // inside it with its own aspect; bo1_yt_box* dvars override for tuning (half width, half height, and the offsets
    // along the screen's forward / right / up axes from its struct)
    extern double __cdecl Dvar_GetFloat(const char *dvarName);
    auto tune = [](const char *name, float def) {
        const float v = static_cast<float>(Dvar_GetFloat(name));
        return v != 0.0f ? v : def;
    };
    const float boxHalfW = tune("bo1_yt_boxw", kScreenHalfW);
    const float boxHalfH = tune("bo1_yt_boxh", kScreenHalfH);
    const float offF = tune("bo1_yt_boxf", kScreenOffF);
    const float offR = tune("bo1_yt_boxr", kScreenOffR);
    const float offU = tune("bo1_yt_boxu", kScreenOffU);
    const float aspect = static_cast<float>(w) / static_cast<float>(h);
    float halfW = boxHalfW, halfH = boxHalfW / aspect;
    if (halfH > boxHalfH)
    {
        halfH = boxHalfH;
        halfW = boxHalfH * aspect;
    }
    const float cx = origin[0] + fwd[0] * offF + right[0] * offR + up[0] * offU;
    const float cy = origin[1] + fwd[1] * offF + right[1] * offR + up[1] * offU;
    const float cz = origin[2] + fwd[2] * offF + right[2] * offR + up[2] * offU;

    const YtVert verts[4] = {
        { cx - right[0] * halfW + up[0] * halfH, cy - right[1] * halfW + up[1] * halfH, cz - right[2] * halfW + up[2] * halfH, 1.0f, 0.0f },
        { cx + right[0] * halfW + up[0] * halfH, cy + right[1] * halfW + up[1] * halfH, cz + right[2] * halfW + up[2] * halfH, 0.0f, 0.0f },
        { cx - right[0] * halfW - up[0] * halfH, cy - right[1] * halfW - up[1] * halfH, cz - right[2] * halfW - up[2] * halfH, 1.0f, 1.0f },
        { cx + right[0] * halfW - up[0] * halfH, cy + right[1] * halfW - up[1] * halfH, cz + right[2] * halfW - up[2] * halfH, 0.0f, 1.0f },
    };

    if (!EnsureScreenShaders(dev))
        return;

    // the view-projection for the vertex shader's m4x4 (row-vector D3D matrices: M = view * proj; c0..c3 = its columns)
    const float *V = viewMatrix, *P = projMatrix;
    float M[16];
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            M[r * 4 + c] = V[r * 4 + 0] * P[0 * 4 + c] + V[r * 4 + 1] * P[1 * 4 + c] + V[r * 4 + 2] * P[2 * 4 + c] +
                           V[r * 4 + 3] * P[3 * 4 + c];
    float consts[16];
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            consts[r * 4 + c] = M[c * 4 + r];

    // everything this draw changes, saved here and put back after it: the engine keeps its own record of the device's
    // state and doesn't set again what it thinks is set (a state block isn't enough: the Metal renderer's are empty, so
    // the game drew on with the screen's settings there and its effects broke)
    IDirect3DVertexShader9 *oldVs = nullptr;
    IDirect3DPixelShader9 *oldPs = nullptr;
    IDirect3DVertexDeclaration9 *oldDecl = nullptr;
    IDirect3DBaseTexture9 *oldTex = nullptr;
    IDirect3DVertexBuffer9 *oldVb = nullptr;
    UINT oldVbOffset = 0, oldVbStride = 0;
    DWORD oldFvf = 0;
    float oldConsts[16] = {};
    static const D3DRENDERSTATETYPE kStates[] = { D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_CULLMODE,
                                                  D3DRS_ALPHABLENDENABLE, D3DRS_ALPHATESTENABLE, D3DRS_CLIPPLANEENABLE,
                                                  D3DRS_COLORWRITEENABLE, D3DRS_SRGBWRITEENABLE, D3DRS_STENCILENABLE };
    static const D3DSAMPLERSTATETYPE kSamplers[] = { D3DSAMP_MINFILTER, D3DSAMP_MAGFILTER, D3DSAMP_MIPFILTER,
                                                     D3DSAMP_ADDRESSU, D3DSAMP_ADDRESSV, D3DSAMP_SRGBTEXTURE };
    DWORD oldStates[sizeof(kStates) / sizeof(kStates[0])] = {};
    DWORD oldSamplers[sizeof(kSamplers) / sizeof(kSamplers[0])] = {};
    dev->GetVertexShader(&oldVs);
    dev->GetPixelShader(&oldPs);
    dev->GetVertexDeclaration(&oldDecl);
    dev->GetFVF(&oldFvf);
    dev->GetTexture(0, &oldTex);
    dev->GetStreamSource(0, &oldVb, &oldVbOffset, &oldVbStride);
    dev->GetVertexShaderConstantF(0, oldConsts, 4);
    for (size_t i = 0; i < sizeof(kStates) / sizeof(kStates[0]); ++i)
        dev->GetRenderState(kStates[i], &oldStates[i]);
    for (size_t i = 0; i < sizeof(kSamplers) / sizeof(kSamplers[0]); ++i)
        dev->GetSamplerState(0, kSamplers[i], &oldSamplers[i]);

    dev->SetVertexShader(g_vs);
    dev->SetPixelShader(g_ps);
    dev->SetVertexDeclaration(g_decl);
    dev->SetVertexShaderConstantF(0, consts, 4);
    dev->SetTexture(0, g_tex);
    dev->SetRenderState(D3DRS_ZENABLE, D3DZB_TRUE);
    dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
    dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
    dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
    dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
    dev->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
    dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
    dev->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
    dev->SetRenderState(D3DRS_STENCILENABLE, FALSE);
    dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
    dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
    dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
    dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
    dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
    dev->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE);
    dev->DrawPrimitiveUP(D3DPT_TRIANGLESTRIP, 2, verts, sizeof(YtVert));

    for (size_t i = 0; i < sizeof(kStates) / sizeof(kStates[0]); ++i)
        dev->SetRenderState(kStates[i], oldStates[i]);
    for (size_t i = 0; i < sizeof(kSamplers) / sizeof(kSamplers[0]); ++i)
        dev->SetSamplerState(0, kSamplers[i], oldSamplers[i]);
    dev->SetVertexShaderConstantF(0, oldConsts, 4);
    dev->SetStreamSource(0, oldVb, oldVbOffset, oldVbStride); // a DrawPrimitiveUP unbinds stream 0
    dev->SetTexture(0, oldTex);
    if (oldDecl)
        dev->SetVertexDeclaration(oldDecl);
    else
        dev->SetFVF(oldFvf);
    dev->SetVertexShader(oldVs);
    dev->SetPixelShader(oldPs);
    for (IUnknown *u : { (IUnknown *)oldVs, (IUnknown *)oldPs, (IUnknown *)oldDecl, (IUnknown *)oldTex, (IUnknown *)oldVb })
        if (u)
            u->Release();
}

void TheaterYT_SetPromptOpen(bool open)
{
    g_promptOpen = open;
}

bool TheaterYT_IsPromptOpen()
{
    return g_promptOpen.load();
}

const char *TheaterYT_StatusText()
{
    static thread_local std::string s_copy;
    std::lock_guard<std::mutex> lk(g_mx);
    s_copy = g_status;
    const int total = g_waitTotal.load();
    const bool waiting = s_copy.rfind("Downloading", 0) == 0 || s_copy.rfind("Preparing", 0) == 0 ||
                         s_copy.rfind("Connecting", 0) == 0 || s_copy.rfind("Waiting", 0) == 0;
    if (waiting && total > 1)
        s_copy += " (" + std::to_string(g_waitReady.load()) + "/" + std::to_string(total) + " players ready)";
    return s_copy.c_str();
}

const char *TheaterYT_Title()
{
    static thread_local std::string s_titleCopy;
    std::lock_guard<std::mutex> lk(g_mx);
    s_titleCopy = g_title;
    return s_titleCopy.c_str();
}

void TheaterYT_ShowQueued(const char *title)
{
    std::lock_guard<std::mutex> lk(g_mx);
    g_queuedText = (title && *title) ? title : "YouTube Video";
    g_queuedUntilMs = SDL_GetTicks() + 5000;
}

const char *TheaterYT_QueuedText()
{
    static thread_local std::string s_qCopy;
    std::lock_guard<std::mutex> lk(g_mx);
    if (g_queuedText.empty() || SDL_GetTicks() > g_queuedUntilMs)
    {
        g_queuedText.clear();
        return "";
    }
    s_qCopy = g_queuedText;
    return s_qCopy.c_str();
}

bool TheaterYT_ConsumeVideoReady()
{
    return g_videoReadySignaled.exchange(false);
}

// inMs: how far ahead of now (or, negative, how long ago) the host's start time is on this player's clock of the
// match: everyone starts at that moment, and a player still downloading joins at the same point later
void TheaterYT_Go(int inMs)
{
    inMs = std::clamp(inMs, -24 * 3600 * 1000, 5000);
    Com_Printf(14, "TheaterYT: go in %d ms\n", inMs);
    g_goAtUs = TheaterNowUs() + static_cast<int64_t>(inMs) * 1000;
    g_goSignal = true;
    g_waitTotal = 0;
}

void TheaterYT_SetWaitCounts(int ready, int total)
{
    g_waitReady = ready;
    g_waitTotal = total;
}

void TheaterYT_GetTimes(int &outElapsedSec, int &outRemainingSec)
{
    outElapsedSec = g_elapsedSec.load();
    outRemainingSec = g_remainingSec.load();
}

void TheaterYT_ProbeInfo(const char *url, int &outDurSec, std::string &outTitle)
{
    outDurSec = 180;
    outTitle = url ? url : "YouTube Video";
    if (!url || !*url)
        return;
    const std::string u(url);
#ifdef __ANDROID__
    if (TheaterYT_UrlAllowed(url))
    {
        bool ok = false;
        const std::string out = BO1And_YtProbe(u, &ok);
        const size_t nl = out.find('\n');
        if (ok && nl != std::string::npos)
        {
            const int sec = atoi(out.c_str());
            if (sec > 0 && sec < 86400)
                outDurSec = sec;
            const std::string t = TheaterYT_CleanText(out.substr(nl + 1));
            if (!t.empty())
                outTitle = t;
        }
    }
    return;
#endif
    if (TheaterYT_UrlAllowed(url))
    {
        const std::string ytdlp = FindOrFetchYtDlp();
        if (!ytdlp.empty())
        {
            int rc = 1;
            const std::string out = RunCapture("\"" + ytdlp + "\" --no-update --no-warnings --no-playlist --print duration --print title -- \"" + u + "\"", &rc);
            if (rc == 0 && !out.empty())
            {
                const size_t nl = out.find_first_of("\r\n");
                const std::string first = (nl == std::string::npos) ? out : out.substr(0, nl);
                const int sec = atoi(first.c_str());
                if (sec > 0 && sec < 86400)
                    outDurSec = sec;
                if (nl != std::string::npos)
                {
                    size_t start = out.find_first_not_of("\r\n", nl);
                    if (start != std::string::npos)
                    {
                        size_t end = out.find_first_of("\r\n", start);
                        // as the Android build does (and search results): text every player's fonts draw the same
                        std::string t = TheaterYT_CleanText(
                            (end == std::string::npos) ? out.substr(start) : out.substr(start, end - start));
                        if (!t.empty())
                            outTitle = t;
                    }
                }
            }
        }
    }
}

// text the game's fonts can draw (and a server command can carry): UTF-8 sequences dropped, quotes and semicolons
// swapped for harmless ones, runs of spaces made one
std::string TheaterYT_CleanText(const std::string &in)
{
    std::string out;
    out.reserve(in.size());
    for (size_t i = 0; i < in.size(); ++i)
    {
        unsigned char c = static_cast<unsigned char>(in[i]);
        if (c >= 0x80)
        {
            // a curly quote or dash keeps its meaning; anything else (accents, emoji) is left out
            if (c == 0xE2 && i + 2 < in.size() && static_cast<unsigned char>(in[i + 1]) == 0x80)
            {
                const unsigned char d = static_cast<unsigned char>(in[i + 2]);
                if (d == 0x98 || d == 0x99)
                    out += '\'';
                else if (d == 0x9C || d == 0x9D)
                    out += '\'';
                else if (d == 0x93 || d == 0x94)
                    out += '-';
                i += 2;
                continue;
            }
            continue;
        }
        if (c < 32)
            c = ' ';
        if (c == '"')
            c = '\'';
        else if (c == ';')
            c = ',';
        else if (c == '\\')
            c = '/';
        if (c == ' ' && (out.empty() || out.back() == ' '))
            continue;
        out += static_cast<char>(c);
    }
    while (!out.empty() && out.back() == ' ')
        out.pop_back();
    return out;
}

// YouTube search through yt-dlp ("ytsearchN:"), one line per video. The query reaches a command line, so only
// letters, digits, spaces and a little punctuation are kept.
bool TheaterYT_Search(const char *query, int maxResults, std::vector<TheaterYTResult> &out, std::string &err)
{
    out.clear();
    err.clear();
    std::string q;
    for (const char *p = query ? query : ""; *p; ++p)
    {
        const unsigned char c = static_cast<unsigned char>(*p);
        if (isalnum(c) || c == ' ' || c == '-' || c == '.' || c == ',' || c == '\'' || c == '?' || c == ':' || c == '+' ||
            c == '#' || c == '(' || c == ')')
            q += static_cast<char>(c);
    }
    while (!q.empty() && q.back() == ' ')
        q.pop_back();
    if (q.empty())
    {
        err = "Type something to search for.";
        return false;
    }
    maxResults = std::clamp(maxResults, 1, 30);
    int rc = 1;
#ifdef __ANDROID__
    bool searched = false;
    const std::string res = BO1And_YtSearch(q, maxResults, &searched);
    rc = searched ? 0 : 1;
#else
    const std::string ytdlp = FindOrFetchYtDlp();
    if (ytdlp.empty())
    {
        err = "yt-dlp could not be downloaded.";
        return false;
    }
    const std::string res = RunCapture("\"" + ytdlp + "\" --no-update --no-warnings --flat-playlist --print "
                                       "\"%(id)s|||%(duration)s|||%(channel)s|||%(title)s\" -- \"ytsearch" +
                                           std::to_string(maxResults) + ":" + q + "\"",
                                       &rc, false);
#endif
    size_t pos = 0;
    while (pos < res.size())
    {
        size_t end = res.find_first_of("\r\n", pos);
        if (end == std::string::npos)
            end = res.size();
        const std::string line = res.substr(pos, end - pos);
        pos = end + 1;
        const size_t a = line.find("|||");
        const size_t b = a == std::string::npos ? a : line.find("|||", a + 3);
        const size_t c = b == std::string::npos ? b : line.find("|||", b + 3);
        if (c == std::string::npos)
            continue;
        TheaterYTResult r;
        r.id = line.substr(0, a);
        if (r.id.size() != 11)
            continue;
        bool idOk = true;
        for (char ch : r.id)
            idOk = idOk && (isalnum(static_cast<unsigned char>(ch)) || ch == '-' || ch == '_');
        if (!idOk)
            continue;
        const std::string dur = line.substr(a + 3, b - a - 3);
        r.durSec = static_cast<int>(atof(dur.c_str()));
        if (r.durSec <= 0)
            continue; // a live stream or a premiere: nothing to download
        r.channel = TheaterYT_CleanText(line.substr(b + 3, c - b - 3));
        if (r.channel == "NA")
            r.channel.clear();
        r.title = TheaterYT_CleanText(line.substr(c + 3));
        if (r.title.empty())
            r.title = "YouTube Video";
        out.push_back(std::move(r));
    }
    if (out.empty())
    {
        err = rc == 0 ? "No videos found." : "The search failed (YouTube could not be reached).";
        if (rc != 0)
            Com_Printf(14, "TheaterYT: search failed: %.300s\n", res.c_str());
        return false;
    }
    return true;
}

std::string TheaterYT_GetClipboard()
{
    std::string text;
#if defined(_WIN32)
    if (OpenClipboard(nullptr))
    {
        if (HANDLE h = GetClipboardData(CF_TEXT))
        {
            if (const char *p = static_cast<const char *>(GlobalLock(h)))
            {
                text = p;
                GlobalUnlock(h);
            }
        }
        CloseClipboard();
    }
#else
    if (char *p = SDL_GetClipboardText())
    {
        text = p;
        SDL_free(p);
    }
#endif
    return text;
}

// ---------------------------------------------------------------------------------------------------------------------
// Thumbnails for the in-game browser: each video's 320x180 picture from i.ytimg.com, fetched with curl on a few
// threads, decoded with FFmpeg into one 1024x512 atlas (160x90 cells), and drawn as plain 2D quads just before the
// frame is shown (TheaterYT_DrawThumbs, from the renderer's present on every platform).
namespace
{
constexpr int kThumbW = 160, kThumbH = 90;
constexpr int kAtlasW = 1024, kAtlasH = 512, kAtlasCols = 6, kAtlasCells = 30;

struct Thumb
{
    int cell = -1;
    bool loaded = false, failed = false, uploaded = false;
    std::vector<uint8_t> px; // kThumbW x kThumbH BGRA once loaded
};
struct ThumbDraw
{
    std::string id;
    float x, y, w, h;
};
std::mutex g_thMx;
std::map<std::string, Thumb> g_thumbs;
std::deque<std::string> g_thumbQueue;
int g_thumbWorkers = 0;
std::vector<ThumbDraw> g_thumbDraws, g_thumbBuild;
uint64_t g_thumbDrawMs = 0;
IDirect3DTexture9 *g_thumbTex = nullptr;
IDirect3DDevice9 *g_thumbDev = nullptr;

bool DecodeImageBgra(const std::string &path, int outW, int outH, std::vector<uint8_t> &out)
{
    AVFormatContext *fmt = nullptr;
    if (avformat_open_input(&fmt, path.c_str(), nullptr, nullptr) != 0)
        return false;
    bool ok = false;
    AVCodecContext *ctx = nullptr;
    AVPacket *pkt = av_packet_alloc();
    AVFrame *frm = av_frame_alloc();
    const int vi = avformat_find_stream_info(fmt, nullptr) >= 0
                       ? av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0)
                       : -1;
    if (vi >= 0)
    {
        const AVCodec *dec = avcodec_find_decoder(fmt->streams[vi]->codecpar->codec_id);
        ctx = dec ? avcodec_alloc_context3(dec) : nullptr;
        if (ctx && avcodec_parameters_to_context(ctx, fmt->streams[vi]->codecpar) >= 0 && avcodec_open2(ctx, dec, nullptr) == 0)
        {
            while (!ok && av_read_frame(fmt, pkt) >= 0)
            {
                if (pkt->stream_index == vi && avcodec_send_packet(ctx, pkt) == 0)
                {
                    avcodec_send_packet(ctx, nullptr); // a still: flush it out now
                    if (avcodec_receive_frame(ctx, frm) == 0 && frm->width > 0 && frm->height > 0)
                    {
                        // fill the cell keeping the picture's shape (a 4:3 picture's middle)
                        const float srcAspect = (float)frm->width / (float)frm->height;
                        const float dstAspect = (float)outW / (float)outH;
                        int cropW = frm->width, cropH = frm->height, cropX = 0, cropY = 0;
                        if (srcAspect > dstAspect)
                        {
                            cropW = (int)(frm->height * dstAspect);
                            cropX = (frm->width - cropW) / 2;
                        }
                        else
                        {
                            cropH = (int)(frm->width / dstAspect);
                            cropY = (frm->height - cropH) / 2;
                        }
                        SwsContext *sws = sws_getContext(cropW, cropH, (AVPixelFormat)frm->format, outW, outH,
                                                         AV_PIX_FMT_BGRA, SWS_BILINEAR, nullptr, nullptr, nullptr);
                        if (sws)
                        {
                            const AVPixFmtDescriptor *d = av_pix_fmt_desc_get((AVPixelFormat)frm->format);
                            const uint8_t *src[4] = {};
                            for (int pl = 0; pl < 4 && frm->data[pl]; ++pl)
                            {
                                const int sx = pl > 0 && d ? (cropX >> d->log2_chroma_w) : cropX;
                                const int sy = pl > 0 && d ? (cropY >> d->log2_chroma_h) : cropY;
                                const int bpp = (d && d->comp[0].step > 0 && pl == 0) ? d->comp[0].step : 1;
                                src[pl] = frm->data[pl] + sy * frm->linesize[pl] + sx * bpp;
                            }
                            out.assign((size_t)outW * outH * 4, 0);
                            uint8_t *dst[4] = { out.data(), nullptr, nullptr, nullptr };
                            int dstStride[4] = { outW * 4, 0, 0, 0 };
                            sws_scale(sws, src, frm->linesize, 0, cropH, dst, dstStride);
                            sws_freeContext(sws);
                            for (size_t i = 3; i < out.size(); i += 4)
                                out[i] = 255;
                            ok = true;
                        }
                    }
                }
                av_packet_unref(pkt);
            }
        }
    }
    av_frame_free(&frm);
    av_packet_free(&pkt);
    if (ctx)
        avcodec_free_context(&ctx);
    avformat_close_input(&fmt);
    return ok;
}

void ThumbWorker()
{
    std::error_code ec;
    for (;;)
    {
        std::string id;
        {
            std::lock_guard<std::mutex> lk(g_thMx);
            if (g_thumbQueue.empty())
            {
                --g_thumbWorkers;
                return;
            }
            id = g_thumbQueue.front();
            g_thumbQueue.pop_front();
            if (!g_thumbs.count(id))
                continue; // no longer wanted
        }
        const fs::path path = fs::temp_directory_path(ec) / ("boz_thumb_" + id + ".jpg");
        int rc = 1;
#if defined(__ANDROID__)
        rc = BO1And_YtFetch("https://i.ytimg.com/vi/" + id + "/mqdefault.jpg", path.string()) ? 0 : 1;
#else
#if defined(_WIN32)
        const char *curl = "curl.exe";
#else
        const char *curl = "curl";
#endif
        RunCapture(std::string(curl) + " -fsSL --max-time 10 -o \"" + path.string() + "\" https://i.ytimg.com/vi/" + id +
                       "/mqdefault.jpg",
                   &rc, false);
#endif
        std::vector<uint8_t> px;
        const bool ok = rc == 0 && DecodeImageBgra(path.string(), kThumbW, kThumbH, px);
        fs::remove(path, ec);
        std::lock_guard<std::mutex> lk(g_thMx);
        auto it = g_thumbs.find(id);
        if (it == g_thumbs.end())
            continue;
        it->second.failed = !ok;
        it->second.loaded = ok;
        it->second.uploaded = false;
        it->second.px = std::move(px);
    }
}
} // namespace

// the thumbnails a result list needs (the browser calls it with each new list): others are dropped, new ones fetched
void TheaterYT_RequestThumbs(const std::vector<std::string> &ids)
{
    std::lock_guard<std::mutex> lk(g_thMx);
    for (auto it = g_thumbs.begin(); it != g_thumbs.end();)
    {
        bool keep = false;
        for (const auto &id : ids)
            keep = keep || id == it->first;
        it = keep ? std::next(it) : g_thumbs.erase(it);
    }
    g_thumbQueue.clear();
    bool used[kAtlasCells] = {};
    for (const auto &t : g_thumbs)
        if (t.second.cell >= 0)
            used[t.second.cell] = true;
    for (const auto &id : ids)
    {
        if (g_thumbs.count(id) || id.size() != 11)
            continue;
        int cell = -1;
        for (int c = 0; c < kAtlasCells && cell < 0; ++c)
            if (!used[c])
                cell = c;
        if (cell < 0)
            break;
        used[cell] = true;
        g_thumbs[id].cell = cell;
        g_thumbQueue.push_back(id);
    }
    while (g_thumbWorkers < 4 && (int)g_thumbQueue.size() > g_thumbWorkers)
    {
        ++g_thumbWorkers;
        std::thread(ThumbWorker).detach();
    }
}

// a frame's thumbnails, in screen pixels: Begin, Add for each, End (the renderer draws the last list ended)
void TheaterYT_ThumbsBegin()
{
    g_thumbBuild.clear();
}

void TheaterYT_ThumbsAdd(const char *id, float x, float y, float w, float h)
{
    g_thumbBuild.push_back({ id, x, y, w, h });
}

void TheaterYT_ThumbsEnd()
{
    std::lock_guard<std::mutex> lk(g_thMx);
    g_thumbDraws = g_thumbBuild;
    g_thumbDrawMs = SDL_GetTicks();
}

void TheaterYT_DrawThumbs(IDirect3DDevice9 *dev)
{
    if (!dev)
        return;
    std::vector<ThumbDraw> draws;
    struct Up
    {
        int cell;
        std::vector<uint8_t> px;
    };
    std::vector<Up> uploads;
    {
        std::lock_guard<std::mutex> lk(g_thMx);
        if (g_thumbDraws.empty() || SDL_GetTicks() - g_thumbDrawMs > 200)
            return; // the browser is closed (its list is old)
        if (g_thumbDev != dev)
        {
            g_thumbTex = nullptr; // another device: the old texture went with it
            g_thumbDev = dev;
            for (auto &t : g_thumbs)
                t.second.uploaded = false;
        }
        for (const auto &d : g_thumbDraws)
        {
            auto it = g_thumbs.find(d.id);
            if (it != g_thumbs.end() && it->second.loaded)
                draws.push_back(d);
        }
        for (auto &t : g_thumbs)
            if (t.second.loaded && !t.second.uploaded && t.second.cell >= 0)
            {
                uploads.push_back({ t.second.cell, t.second.px });
                t.second.uploaded = true;
            }
    }
    if (draws.empty() && uploads.empty())
        return;
    if (!g_thumbTex &&
        FAILED(dev->CreateTexture(kAtlasW, kAtlasH, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &g_thumbTex, nullptr)))
    {
        g_thumbTex = nullptr;
        return;
    }
    for (const Up &u : uploads)
    {
        const int cx = (u.cell % kAtlasCols) * kThumbW, cy = (u.cell / kAtlasCols) * kThumbH;
        RECT r = { cx, cy, cx + kThumbW, cy + kThumbH };
        D3DLOCKED_RECT lr = {};
        if (SUCCEEDED(g_thumbTex->LockRect(0, &lr, &r, 0)))
        {
            for (int y = 0; y < kThumbH; ++y)
                std::memcpy(static_cast<uint8_t *>(lr.pBits) + y * lr.Pitch, u.px.data() + y * kThumbW * 4, kThumbW * 4);
            g_thumbTex->UnlockRect(0);
        }
    }
    if (draws.empty() || !EnsureScreenShaders(dev))
        return;

    IDirect3DSurface9 *rt = nullptr;
    D3DSURFACE_DESC rd = {};
    if (FAILED(dev->GetRenderTarget(0, &rt)) || !rt)
        return;
    rt->GetDesc(&rd);
    rt->Release();
    const float W = (float)rd.Width, H = (float)rd.Height;
    if (W <= 0 || H <= 0)
        return;

    std::vector<YtVert> v;
    v.reserve(draws.size() * 6);
    {
        std::lock_guard<std::mutex> lk(g_thMx);
        for (const auto &d : draws)
        {
            auto it = g_thumbs.find(d.id);
            if (it == g_thumbs.end() || it->second.cell < 0)
                continue;
            const int cell = it->second.cell;
            const float u0 = (float)((cell % kAtlasCols) * kThumbW) / kAtlasW;
            const float v0 = (float)((cell / kAtlasCols) * kThumbH) / kAtlasH;
            const float u1 = u0 + (float)kThumbW / kAtlasW, v1 = v0 + (float)kThumbH / kAtlasH;
            const YtVert a = { d.x, d.y, 0.0f, u0, v0 }, b = { d.x + d.w, d.y, 0.0f, u1, v0 },
                         c = { d.x, d.y + d.h, 0.0f, u0, v1 }, e = { d.x + d.w, d.y + d.h, 0.0f, u1, v1 };
            v.insert(v.end(), { a, b, c, b, e, c });
        }
    }
    if (v.empty())
        return;
    // pixels to clip space (with D3D9's half-pixel offset), as c0..c3 rows
    const float consts[16] = { 2.0f / W, 0, 0, -1.0f - 1.0f / W, 0, -2.0f / H, 0, 1.0f + 1.0f / H,
                               0,        0, 0, 0.5f,             0, 0,         0, 1.0f };

    IDirect3DVertexShader9 *oldVs = nullptr;
    IDirect3DPixelShader9 *oldPs = nullptr;
    IDirect3DVertexDeclaration9 *oldDecl = nullptr;
    IDirect3DBaseTexture9 *oldTex = nullptr;
    IDirect3DVertexBuffer9 *oldVb = nullptr;
    UINT oldVbOffset = 0, oldVbStride = 0;
    DWORD oldFvf = 0;
    float oldConsts[16] = {};
    D3DVIEWPORT9 oldVp = {};
    static const D3DRENDERSTATETYPE kStates[] = { D3DRS_ZENABLE, D3DRS_ZWRITEENABLE, D3DRS_CULLMODE,
                                                  D3DRS_ALPHABLENDENABLE, D3DRS_ALPHATESTENABLE, D3DRS_CLIPPLANEENABLE,
                                                  D3DRS_COLORWRITEENABLE, D3DRS_SRGBWRITEENABLE, D3DRS_STENCILENABLE,
                                                  D3DRS_SCISSORTESTENABLE };
    static const D3DSAMPLERSTATETYPE kSamplers[] = { D3DSAMP_MINFILTER, D3DSAMP_MAGFILTER, D3DSAMP_MIPFILTER,
                                                     D3DSAMP_ADDRESSU, D3DSAMP_ADDRESSV, D3DSAMP_SRGBTEXTURE };
    DWORD oldStates[sizeof(kStates) / sizeof(kStates[0])] = {};
    DWORD oldSamplers[sizeof(kSamplers) / sizeof(kSamplers[0])] = {};
    dev->GetVertexShader(&oldVs);
    dev->GetPixelShader(&oldPs);
    dev->GetVertexDeclaration(&oldDecl);
    dev->GetFVF(&oldFvf);
    dev->GetTexture(0, &oldTex);
    dev->GetStreamSource(0, &oldVb, &oldVbOffset, &oldVbStride);
    dev->GetVertexShaderConstantF(0, oldConsts, 4);
    dev->GetViewport(&oldVp);
    for (size_t i = 0; i < sizeof(kStates) / sizeof(kStates[0]); ++i)
        dev->GetRenderState(kStates[i], &oldStates[i]);
    for (size_t i = 0; i < sizeof(kSamplers) / sizeof(kSamplers[0]); ++i)
        dev->GetSamplerState(0, kSamplers[i], &oldSamplers[i]);

    if (SUCCEEDED(dev->BeginScene()))
    {
        const D3DVIEWPORT9 vp = { 0, 0, rd.Width, rd.Height, 0.0f, 1.0f };
        dev->SetViewport(&vp);
        dev->SetVertexShader(g_vs);
        dev->SetPixelShader(g_ps);
        dev->SetVertexDeclaration(g_decl);
        dev->SetVertexShaderConstantF(0, consts, 4);
        dev->SetTexture(0, g_thumbTex);
        dev->SetRenderState(D3DRS_ZENABLE, D3DZB_FALSE);
        dev->SetRenderState(D3DRS_ZWRITEENABLE, FALSE);
        dev->SetRenderState(D3DRS_CULLMODE, D3DCULL_NONE);
        dev->SetRenderState(D3DRS_ALPHABLENDENABLE, FALSE);
        dev->SetRenderState(D3DRS_ALPHATESTENABLE, FALSE);
        dev->SetRenderState(D3DRS_CLIPPLANEENABLE, 0);
        dev->SetRenderState(D3DRS_COLORWRITEENABLE, 0xF);
        dev->SetRenderState(D3DRS_SRGBWRITEENABLE, FALSE);
        dev->SetRenderState(D3DRS_STENCILENABLE, FALSE);
        dev->SetRenderState(D3DRS_SCISSORTESTENABLE, FALSE);
        dev->SetSamplerState(0, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
        dev->SetSamplerState(0, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
        dev->SetSamplerState(0, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
        dev->SetSamplerState(0, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
        dev->SetSamplerState(0, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
        dev->SetSamplerState(0, D3DSAMP_SRGBTEXTURE, FALSE);
        dev->DrawPrimitiveUP(D3DPT_TRIANGLELIST, (UINT)(v.size() / 3), v.data(), sizeof(YtVert));
        dev->EndScene();
    }

    dev->SetViewport(&oldVp);
    for (size_t i = 0; i < sizeof(kStates) / sizeof(kStates[0]); ++i)
        dev->SetRenderState(kStates[i], oldStates[i]);
    for (size_t i = 0; i < sizeof(kSamplers) / sizeof(kSamplers[0]); ++i)
        dev->SetSamplerState(0, kSamplers[i], oldSamplers[i]);
    dev->SetVertexShaderConstantF(0, oldConsts, 4);
    dev->SetStreamSource(0, oldVb, oldVbOffset, oldVbStride);
    dev->SetTexture(0, oldTex);
    if (oldDecl)
        dev->SetVertexDeclaration(oldDecl);
    else
        dev->SetFVF(oldFvf);
    dev->SetVertexShader(oldVs);
    dev->SetPixelShader(oldPs);
    for (IUnknown *u : { (IUnknown *)oldVs, (IUnknown *)oldPs, (IUnknown *)oldDecl, (IUnknown *)oldTex, (IUnknown *)oldVb })
        if (u)
            u->Release();
}

void TheaterYT_SetPlaybackState(bool playing, int votes, int needed)
{
    g_netPlaying = playing;
    g_skipVotes = votes;
    g_skipNeeded = needed;
}

bool TheaterYT_IsPlaying()
{
    return g_netPlaying.load();
}

int TheaterYT_SkipVotes()
{
    return g_skipVotes.load();
}

int TheaterYT_SkipNeeded()
{
    return g_skipNeeded.load();
}

void TheaterYT_SetInBooth(bool inBooth)
{
    g_inBooth = inBooth;
}

bool TheaterYT_IsInBooth()
{
    return g_inBooth.load();
}

void TheaterYT_ToggleMute()
{
    g_userMuted = !g_userMuted.load();
}

bool TheaterYT_IsMuted()
{
    return g_userMuted.load();
}

void TheaterYT_AdjustVolume(float delta)
{
    // whole 10% steps (no drift from adding floats)
    const float v = std::clamp(std::round((g_userVolume.load() + delta) * 10.0f) / 10.0f, 0.0f, 1.0f);
    g_userVolume = v;
    if (v > 0.0f && delta > 0.0f)
        g_userMuted = false;
}

float TheaterYT_GetVolume()
{
    return g_userVolume.load();
}

void TheaterYT_ToggleAudioEverywhere()
{
    g_audioEverywhere = !g_audioEverywhere.load();
}

bool TheaterYT_IsAudioEverywhere()
{
    return g_audioEverywhere.load();
}

void TheaterYT_ToggleDuckGameAudio()
{
    g_duckGameAudio = !g_duckGameAudio.load();
}

bool TheaterYT_IsDuckGameAudio()
{
    return g_duckGameAudio.load();
}

float TheaterYT_GameAudioScale()
{
    return (g_duckGameAudio.load() && g_netPlaying.load()) ? 0.5f : 1.0f;
}
