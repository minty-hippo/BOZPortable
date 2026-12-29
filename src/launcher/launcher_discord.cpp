// BOZportable launcher: Discord Rich Presence and lobby invites over Discord's local IPC (see launcher_discord.h).
//
// The IPC: a named pipe (Windows, \\.\pipe\discord-ipc-N) or a Unix socket ($TMPDIR/discord-ipc-N) carrying frames of
// [uint32 opcode][uint32 length][JSON]. Opcodes: 0 handshake, 1 frame, 2 close, 3 ping, 4 pong.
#include "launcher_discord.h"

#include <atomic>
#include <chrono>
#include <cerrno>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

namespace bo1l
{
namespace net
{
void LogLine(const char *line);
}

namespace discord
{
namespace
{
std::mutex g_mx;
std::thread g_thread;
std::atomic<bool> g_run{ false }, g_connected{ false }, g_ready{ false };
std::string g_appId, g_exePath;
Presence g_want;            // guarded by g_mx
bool g_wantDirty = false;   // guarded by g_mx
std::vector<std::string> g_joins; // guarded by g_mx
int64_t g_startedAt = 0;

void Log(const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    net::LogLine(buf);
}

// ---- transport
#if defined(_WIN32)
HANDLE g_pipe = INVALID_HANDLE_VALUE;
bool Open()
{
    for (int i = 0; i < 10; ++i)
    {
        char name[64];
        snprintf(name, sizeof(name), "\\\\.\\pipe\\discord-ipc-%d", i);
        HANDLE h = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h != INVALID_HANDLE_VALUE)
        {
            g_pipe = h;
            return true;
        }
    }
    return false;
}
void Close()
{
    if (g_pipe != INVALID_HANDLE_VALUE)
        CloseHandle(g_pipe);
    g_pipe = INVALID_HANDLE_VALUE;
}
bool Write(const void *d, size_t n)
{
    DWORD w = 0;
    return g_pipe != INVALID_HANDLE_VALUE && WriteFile(g_pipe, d, (DWORD)n, &w, nullptr) && w == n;
}
// reads what is there without waiting; false when the pipe is gone
bool ReadAvail(std::string &into)
{
    if (g_pipe == INVALID_HANDLE_VALUE)
        return false;
    DWORD avail = 0;
    if (!PeekNamedPipe(g_pipe, nullptr, 0, nullptr, &avail, nullptr))
        return false;
    while (avail > 0)
    {
        char buf[4096];
        DWORD got = 0;
        if (!ReadFile(g_pipe, buf, avail < sizeof(buf) ? avail : (DWORD)sizeof(buf), &got, nullptr) || got == 0)
            return false;
        into.append(buf, got);
        avail -= got;
    }
    return true;
}
#else
int g_sock = -1;
bool Open()
{
    const char *dirs[] = { getenv("XDG_RUNTIME_DIR"), getenv("TMPDIR"), getenv("TMP"), getenv("TEMP"), "/tmp" };
    for (const char *dir : dirs)
    {
        if (!dir || !*dir)
            continue;
        // Discord's own socket, and those of its Flatpak and Snap packages (in the runtime directory)
        static const char *const kSub[] = { "", "app/com.discordapp.Discord/", "snap.discord/", "snap.discord-canary/" };
        for (int k = 0; k < 40; ++k)
        {
            const int i = k % 10;
            const char *sub = kSub[k / 10];
            sockaddr_un a{};
            a.sun_family = AF_UNIX;
            std::string d = dir;
            if (!d.empty() && d.back() == '/')
                d.pop_back();
            snprintf(a.sun_path, sizeof(a.sun_path), "%s/%sdiscord-ipc-%d", d.c_str(), sub, i);
            const int s = socket(AF_UNIX, SOCK_STREAM, 0);
            if (s < 0)
                return false;
#ifdef SO_NOSIGPIPE
            int on = 1;
            setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#endif
            if (connect(s, reinterpret_cast<sockaddr *>(&a), sizeof(a)) == 0)
            {
                fcntl(s, F_SETFL, fcntl(s, F_GETFL, 0) | O_NONBLOCK);
                g_sock = s;
                return true;
            }
            close(s);
        }
    }
    return false;
}
void Close()
{
    if (g_sock >= 0)
        close(g_sock);
    g_sock = -1;
}
bool Write(const void *d, size_t n)
{
    const char *p = static_cast<const char *>(d);
    while (n > 0 && g_sock >= 0)
    {
#ifdef MSG_NOSIGNAL
        const ssize_t w = send(g_sock, p, n, MSG_NOSIGNAL);
#else
        const ssize_t w = send(g_sock, p, n, 0);
#endif
        if (w < 0)
        {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                continue;
            }
            return false;
        }
        p += w;
        n -= (size_t)w;
    }
    return n == 0;
}
bool ReadAvail(std::string &into)
{
    if (g_sock < 0)
        return false;
    for (;;)
    {
        char buf[4096];
        const ssize_t got = recv(g_sock, buf, sizeof(buf), 0);
        if (got > 0)
        {
            into.append(buf, (size_t)got);
            continue;
        }
        if (got == 0)
            return false;
        return errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;
    }
}
#endif

bool SendFrame(uint32_t op, const std::string &json)
{
    std::string f(8, '\0');
    const uint32_t len = (uint32_t)json.size();
    memcpy(&f[0], &op, 4);
    memcpy(&f[4], &len, 4);
    f += json;
    return Write(f.data(), f.size());
}

// ---- JSON (only what this needs)
std::string Esc(const std::string &s)
{
    std::string o;
    for (unsigned char c : s)
    {
        if (c == '"' || c == '\\')
            o += '\\', o += (char)c;
        else if (c < 0x20)
        {
            char b[8];
            snprintf(b, sizeof(b), "\\u%04x", c);
            o += b;
        }
        else
            o += (char)c;
    }
    return o;
}
// the string value of "key" at or after `from` (no nesting awareness: keys here are distinct enough)
std::string StrField(const std::string &j, const char *key, size_t from = 0)
{
    const std::string k = std::string("\"") + key + "\"";
    size_t p = j.find(k, from);
    if (p == std::string::npos)
        return {};
    p = j.find(':', p + k.size());
    if (p == std::string::npos)
        return {};
    p = j.find_first_not_of(" \t\r\n", p + 1);
    if (p == std::string::npos || j[p] != '"')
        return {};
    std::string out;
    for (size_t i = p + 1; i < j.size(); ++i)
    {
        if (j[i] == '\\' && i + 1 < j.size())
        {
            out += j[++i];
            continue;
        }
        if (j[i] == '"')
            break;
        out += j[i];
    }
    return out;
}

int g_nonce = 0;
std::string Nonce()
{
    return std::to_string(++g_nonce);
}

uint64_t Pid()
{
#if defined(_WIN32)
    return GetCurrentProcessId();
#else
    return (uint64_t)getpid();
#endif
}

std::string PartyId(const std::string &code)
{
    // a stable id for the lobby that does not spell out the code
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : code)
        h = (h ^ c) * 1099511628211ull;
    char b[32];
    snprintf(b, sizeof(b), "bo1z-%016llx", (unsigned long long)h);
    return b;
}

std::string ActivityJson(const Presence &p)
{
    // details (first line) and state (second line); a party's size shows after the state as "(2 of 4)"
    std::string details, state;
    const std::string round = p.round > 0 ? "Round " + std::to_string(p.round) : std::string();
    if (p.inLobby)
    {
        details = p.mapLabel.empty() ? std::string("Zombies") : p.mapLabel;
        if (p.inGame)
            state = round.empty() ? std::string("In a match") : round;
        else
            state = p.isHost ? "Hosting a lobby" : "In a lobby";
    }
    else if (p.inGame)
    {
        details = p.mapLabel.empty() ? std::string("Zombies") : p.mapLabel;
        state = p.offline.empty() ? std::string("Playing") : p.offline;
        if (!round.empty())
            state += " - " + round;
    }
    else
        details = "In the menus";
    if (p.inGame && p.vr)
        details += " (VR)";
    std::string a = "{";
    a += "\"details\":\"" + Esc(details) + "\",";
    if (!state.empty())
        a += "\"state\":\"" + Esc(state) + "\",";
    a += "\"timestamps\":{\"start\":" + std::to_string(g_startedAt) + "},";
    // (the picture's caption: the map being played, else the project)
    a += "\"assets\":{\"large_image\":\"bo1z\",\"large_text\":\"" +
         Esc(p.inGame && !p.mapLabel.empty() ? p.mapLabel + " - BOZportable" : std::string("BOZportable")) + "\"},";
    bool joinable = false;
    if (p.inLobby && !p.code.empty())
    {
        a += "\"party\":{\"id\":\"" + PartyId(p.code) + "\",\"size\":[" + std::to_string(p.players < 1 ? 1 : p.players) +
             "," + std::to_string(p.maxPlayers < 1 ? 4 : p.maxPlayers) + "]},";
        if (p.canInvite && p.code.size() <= 120)
        {
            a += "\"secrets\":{\"join\":\"" + Esc(p.code) + "\"},";
            joinable = true;
        }
    }
    else if (!p.inLobby && p.inGame && p.localPlayers > 1)
    {
        // splitscreen: the players on this machine, "(2 of 4)"
        a += "\"party\":{\"id\":\"bo1z-local-" + std::to_string((long long)g_startedAt) + "\",\"size\":[" +
             std::to_string(p.localPlayers) + ",4]},";
    }
    // a link to the project (Discord shows buttons only without a join invite)
    if (!joinable)
        a += "\"buttons\":[{\"label\":\"Get BOZportable\",\"url\":\"https://github.com/minty-hippo/BOZPortable\"}],";
    a += "\"instance\":false}";
    return a;
}

// Discord starts the game for an accepted invite with the command we register for our application ID
void RegisterLaunch()
{
    if (g_exePath.empty())
        return;
#if defined(_WIN32)
    const std::string key = "Software\\Classes\\discord-" + g_appId;
    HKEY k = nullptr;
    if (RegCreateKeyExA(HKEY_CURRENT_USER, key.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS)
        return;
    const std::string desc = "URL:Run game " + g_appId + " protocol";
    RegSetValueExA(k, nullptr, 0, REG_SZ, (const BYTE *)desc.c_str(), (DWORD)desc.size() + 1);
    RegSetValueExA(k, "URL Protocol", 0, REG_SZ, (const BYTE *)"", 1);
    RegCloseKey(k);
    const std::string cmd = "\"" + g_exePath + "\"";
    if (RegCreateKeyExA(HKEY_CURRENT_USER, (key + "\\DefaultIcon").c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) ==
        ERROR_SUCCESS)
    {
        RegSetValueExA(k, nullptr, 0, REG_SZ, (const BYTE *)g_exePath.c_str(), (DWORD)g_exePath.size() + 1);
        RegCloseKey(k);
    }
    if (RegCreateKeyExA(HKEY_CURRENT_USER, (key + "\\shell\\open\\command").c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &k,
                        nullptr) == ERROR_SUCCESS)
    {
        RegSetValueExA(k, nullptr, 0, REG_SZ, (const BYTE *)cmd.c_str(), (DWORD)cmd.size() + 1);
        RegCloseKey(k);
    }
#elif defined(__APPLE__)
    const char *home = getenv("HOME");
    if (!home)
        return;
    std::error_code ec;
    const std::filesystem::path dir = std::filesystem::path(home) / "Library/Application Support/discord/games";
    std::filesystem::create_directories(dir, ec);
    std::ofstream f(dir / (g_appId + ".json"), std::ios::trunc);
    // an app bundle is opened as such; a bare binary is run
    std::string cmd = g_exePath;
    const size_t app = cmd.find(".app/");
    if (app != std::string::npos)
        cmd = "open \"" + cmd.substr(0, app + 4) + "\"";
    else
        cmd = "\"" + cmd + "\"";
    f << "{\"command\": \"" << Esc(cmd) << "\"}";
#endif
}

void HandleFrame(uint32_t op, const std::string &json)
{
    if (op == 3) // ping
    {
        SendFrame(4, json);
        return;
    }
    if (op == 2) // close
    {
        Log("discord: closed (%s)", StrField(json, "message").c_str());
        Close();
        g_connected = false;
        return;
    }
    if (op != 1)
        return;
    // events come as "cmd":"DISPATCH"; the answers to our own commands name the event they subscribed to in their
    // data (read as an event, a SUBSCRIBE's answer looked like an accepted invite)
    if (StrField(json, "cmd") != "DISPATCH")
    {
        if (StrField(json, "evt") == "ERROR")
            Log("discord: error %s", StrField(json, "message").c_str());
        return;
    }
    const std::string evt = StrField(json, "evt");
    if (evt == "READY")
    {
        g_ready = true;
        Log("discord: connected");
        SendFrame(1, "{\"cmd\":\"SUBSCRIBE\",\"evt\":\"ACTIVITY_JOIN\",\"nonce\":\"" + Nonce() + "\"}");
        SendFrame(1, "{\"cmd\":\"SUBSCRIBE\",\"evt\":\"ACTIVITY_JOIN_REQUEST\",\"nonce\":\"" + Nonce() + "\"}");
        std::lock_guard<std::mutex> lk(g_mx);
        g_wantDirty = true;
    }
    else if (evt == "ACTIVITY_JOIN")
    {
        const std::string secret = StrField(json, "secret");
        Log("discord: invite accepted, joining");
        if (!secret.empty())
        {
            std::lock_guard<std::mutex> lk(g_mx);
            g_joins.push_back(secret);
        }
    }
    else if (evt == "ACTIVITY_JOIN_REQUEST")
    {
        // someone pressed "Ask to join": let them in while the lobby takes players (the host can still lock it or
        // remove them in the lobby)
        const size_t u = json.find("\"user\"");
        const std::string id = u == std::string::npos ? std::string() : StrField(json, "id", u);
        bool open;
        {
            std::lock_guard<std::mutex> lk(g_mx);
            open = g_want.canInvite;
        }
        if (!id.empty())
        {
            const char *cmd = open ? "SEND_ACTIVITY_JOIN_INVITE" : "CLOSE_ACTIVITY_REQUEST";
            Log("discord: %s asked to join: %s", StrField(json, "username", u).c_str(), open ? "accepted" : "lobby is closed");
            SendFrame(1, std::string("{\"cmd\":\"") + cmd + "\",\"args\":{\"user_id\":\"" + Esc(id) + "\"},\"nonce\":\"" +
                             Nonce() + "\"}");
        }
    }
    else if (evt == "ERROR")
        Log("discord: error %s", StrField(json, "message").c_str());
}

void ThreadMain()
{
    std::string in;
    auto lastTry = std::chrono::steady_clock::now() - std::chrono::seconds(60);
    auto lastSent = lastTry;
    std::string lastActivity;
    bool registered = false;
    while (g_run)
    {
        const auto now = std::chrono::steady_clock::now();
        if (!g_connected && now - lastTry > std::chrono::seconds(10))
        {
            lastTry = now;
            Close();
            in.clear();
            lastActivity.clear();
            g_ready = false;
            if (Open())
            {
                if (!registered)
                {
                    RegisterLaunch();
                    registered = true;
                }
                SendFrame(0, "{\"v\":1,\"client_id\":\"" + Esc(g_appId) + "\"}");
                g_connected = true; // until READY or a failure says otherwise
            }
        }
        if (g_connected)
        {
            if (!ReadAvail(in))
            {
                Log("discord: disconnected");
                Close();
                g_connected = false;
                in.clear();
                continue;
            }
            while (in.size() >= 8)
            {
                uint32_t op = 0, len = 0;
                memcpy(&op, in.data(), 4);
                memcpy(&len, in.data() + 4, 4);
                if (len > (1u << 20))
                {
                    Close();
                    g_connected = false;
                    in.clear();
                    break;
                }
                if (in.size() < 8 + (size_t)len)
                    break;
                const std::string body = in.substr(8, len);
                in.erase(0, 8 + (size_t)len);
                HandleFrame(op, body);
            }
            // presence: on change, at most once every 4 s (Discord allows 5 updates in 20 s)
            Presence want;
            bool dirty;
            {
                std::lock_guard<std::mutex> lk(g_mx);
                want = g_want;
                dirty = g_wantDirty;
            }
            if (g_ready && dirty && now - lastSent > std::chrono::seconds(4))
            {
                const std::string act = ActivityJson(want);
                if (act != lastActivity)
                {
                    SendFrame(1, "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":" + std::to_string(Pid()) +
                                     ",\"activity\":" + act + "},\"nonce\":\"" + Nonce() + "\"}");
                    lastActivity = act;
                    lastSent = now;
                }
                std::lock_guard<std::mutex> lk(g_mx);
                g_wantDirty = false;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    if (g_connected && g_ready)
        SendFrame(1, "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":" + std::to_string(Pid()) + ",\"activity\":null},\"nonce\":\"" +
                         Nonce() + "\"}"); // the launcher is closing: the status goes with it
    Close();
    g_connected = false;
}
} // namespace

void Init(const std::string &appId, const std::string &exePath)
{
    Shutdown();
    if (appId.empty() || appId.find_first_not_of("0123456789") != std::string::npos)
        return;
    g_appId = appId;
    g_exePath = exePath;
    g_startedAt = (int64_t)time(nullptr);
    g_run = true;
    g_thread = std::thread(ThreadMain);
}

void Shutdown()
{
    g_run = false;
    if (g_thread.joinable())
        g_thread.join();
}

bool Enabled()
{
    return g_run;
}

bool Connected()
{
    return g_ready;
}

void SetPresence(const Presence &p)
{
    std::lock_guard<std::mutex> lk(g_mx);
    const bool changed = p.inLobby != g_want.inLobby || p.inGame != g_want.inGame || p.canInvite != g_want.canInvite ||
                         p.isHost != g_want.isHost || p.mapLabel != g_want.mapLabel || p.code != g_want.code ||
                         p.players != g_want.players || p.maxPlayers != g_want.maxPlayers || p.round != g_want.round ||
                         p.offline != g_want.offline || p.localPlayers != g_want.localPlayers || p.vr != g_want.vr;
    if (changed)
    {
        // the elapsed time counts from entering the menus, a lobby, or a match
        if (p.inLobby != g_want.inLobby || p.inGame != g_want.inGame)
            g_startedAt = (int64_t)time(nullptr);
        g_want = p;
        g_wantDirty = true;
    }
}

bool TakeJoin(std::string *code)
{
    std::lock_guard<std::mutex> lk(g_mx);
    if (g_joins.empty())
        return false;
    *code = g_joins.front();
    g_joins.erase(g_joins.begin());
    return true;
}
} // namespace discord
} // namespace bo1l
