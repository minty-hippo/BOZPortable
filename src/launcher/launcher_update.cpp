// BOZportable launcher: update from GitHub (source + local build).
//
// The launcher keeps (or finds) a git checkout of the project, fetches it, and on request pulls, rebuilds it with the
// project's own build script (build-win64.ps1 on Windows, tools/macos/build_local.sh on macOS), installs the new game
// next to the old one and restarts. The checkout is the first folder above the game that is a git repository with
// CMakeLists.txt, else <game>/source (cloned on first use). Missing build tools (Git, the compiler, CMake, vcpkg; on macOS
// the Command Line Tools and Homebrew) are installed first, with the player's permission. git never prompts in a terminal.
//
// Linux arm64 (the Steam Frame, SteamOS: no compilers there) updates from prebuilt packages instead: each channel's
// build is a GitHub release ("frame-main", "frame-experimental") whose asset BOZportable-linux-arm64.tar.gz is the
// game folder tools/linux/build_arm64.sh makes (the program, lib/, the project's own data; never the game's files) and
// whose notes begin "commit <sha>". The launcher compares that with SOURCE_COMMIT, downloads, unpacks and installs it.
#include "launcher_update.h"
#include <portable/bo1_import.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <atomic>
#include <mutex>
#include <thread>

#if defined(_WIN32)
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#else
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

namespace fs = std::filesystem;

#if defined(__linux__) && !defined(__ANDROID__) && (defined(__aarch64__) || defined(__x86_64__))
#define BO1L_PREBUILT 1
#else
#define BO1L_PREBUILT 0
#endif

namespace bo1l::update
{
namespace
{
std::mutex g_mx;
Status g_status;
std::mutex g_toolsMx;
std::vector<ToolInfo> g_tools;
std::thread g_toolsThread;
std::atomic<bool> g_toolsScanning{ false };
void ScanTools();
std::thread g_worker;
std::string g_gameDir, g_exePath, g_repoUrl;
void (*g_log)(const char *) = nullptr;

void SetState(State s, const std::string &msg, float progress = -1.0f, const std::string &progressLabel = {})
{
    std::lock_guard<std::mutex> lk(g_mx);
    g_status.state = s;
    g_status.message = msg;
    if (progress >= 0.0f)
        g_status.progress = progress;
    if (!progressLabel.empty())
        g_status.progressLabel = progressLabel;
    else if (s != State::Working && s != State::Checking)
        g_status.progressLabel.clear();
}

thread_local bool t_quiet = false; // the disk-use scan: its commands stay out of the log

void AddLine(const std::string &line)
{
    if (t_quiet)
        return;
    if (g_log)
        g_log(("update: " + line).c_str());
    std::lock_guard<std::mutex> lk(g_mx);
    // Parse Ninja step progress "[cur/total]" during builds
    if (g_status.state == State::Working && !line.empty() && line[0] == '[')
    {
        const size_t slash = line.find('/');
        const size_t close = line.find(']');
        if (slash != std::string::npos && close != std::string::npos && slash > 1 && close > slash + 1 && close < 20)
        {
            const int cur = atoi(line.substr(1, slash - 1).c_str());
            const int tot = atoi(line.substr(slash + 1, close - slash - 1).c_str());
            if (cur > 0 && tot > 0 && cur <= tot)
            {
                g_status.progress = 0.25f + 0.65f * (static_cast<float>(cur) / static_cast<float>(tot));
                g_status.progressLabel = "Building (" + std::to_string(cur) + "/" + std::to_string(tot) + ")";
            }
        }
    }
    g_status.lines.push_back(line);
    if (g_status.lines.size() > 200)
        g_status.lines.erase(g_status.lines.begin(), g_status.lines.begin() + 50);
}

// runs a command, streaming its output into the status lines; returns the exit code (-1: could not start)
int Run(const std::string &cmd, const std::string &cwd, std::string *output = nullptr)
{
    AddLine("> " + cmd);
#if defined(_WIN32)
    SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0))
        return -1;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOA si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi = {};
    std::string line = "cmd.exe /d /s /c \"" + cmd + "\"";
    SetEnvironmentVariableA("GIT_TERMINAL_PROMPT", "0");
    if (!CreateProcessA(nullptr, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
                        cwd.empty() ? nullptr : cwd.c_str(), &si, &pi))
    {
        CloseHandle(rd);
        CloseHandle(wr);
        AddLine("could not start the command (error " + std::to_string(GetLastError()) + ")");
        return -1;
    }
    CloseHandle(wr);
    std::string pending;
    char buf[4096];
    DWORD n = 0;
    while (ReadFile(rd, buf, sizeof(buf), &n, nullptr) && n > 0)
    {
        pending.append(buf, n);
        if (output)
            output->append(buf, n);
        size_t nl;
        while ((nl = pending.find_first_of("\r\n")) != std::string::npos)
        {
            if (nl > 0)
                AddLine(pending.substr(0, nl));
            pending.erase(0, nl + 1);
        }
    }
    if (!pending.empty())
        AddLine(pending);
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (int)code;
#else
    setenv("GIT_TERMINAL_PROMPT", "0", 1);
    std::string qcwd;
    for (char c : cwd)
        qcwd += c == '\'' ? std::string("'\\''") : std::string(1, c);
    const std::string full = (cwd.empty() ? "" : "cd '" + qcwd + "' && ") + cmd + " 2>&1";
    FILE *p = popen(full.c_str(), "r");
    if (!p)
        return -1;
    char buf[4096];
    while (fgets(buf, sizeof(buf), p))
    {
        std::string l = buf;
        if (output)
            *output += l;
        while (!l.empty() && (l.back() == '\n' || l.back() == '\r'))
            l.pop_back();
        AddLine(l);
    }
    const int st = pclose(p);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
#endif
}

std::string g_branch = "main";

std::string Branch()
{
    std::lock_guard<std::mutex> lk(g_mx);
    return g_branch;
}

std::string Quote(const std::string &s)
{
#if defined(_WIN32)
    return "\"" + s + "\"";
#else
    return "'" + s + "'";
#endif
}

std::string Trim(std::string s)
{
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' '))
        s.pop_back();
    while (!s.empty() && (s.front() == ' ' || s.front() == '\n'))
        s.erase(0, 1);
    return s;
}

std::string FindSource()
{
    std::error_code ec;
    fs::path p = fs::path(g_gameDir);
    for (int i = 0; i < 6 && !p.empty(); ++i)
    {
        if (fs::exists(p / "CMakeLists.txt", ec) && fs::exists(p / ".git", ec))
            return p.string();
        const fs::path parent = p.parent_path();
        if (parent == p)
            break;
        p = parent;
    }
    return (fs::path(g_gameDir) / "source").string();
}

// What this launcher itself installed (launcher/buildtools_installed.txt: "winget:<id>", "dir:<path>", "brew:<formula>",
// "clt", "homebrew"): Uninstall Build Tools removes only these, never a tool the player had before
fs::path RecordFile()
{
    return fs::path(g_gameDir) / "launcher" / "buildtools_installed.txt";
}

std::vector<std::string> Recorded()
{
    std::vector<std::string> out;
    std::ifstream f(RecordFile());
    std::string l;
    while (std::getline(f, l))
    {
        while (!l.empty() && (l.back() == '\r' || l.back() == ' '))
            l.pop_back();
        if (!l.empty())
            out.push_back(l);
    }
    return out;
}

bool IsRecorded(const std::string &key)
{
    const std::vector<std::string> r = Recorded();
    return std::find(r.begin(), r.end(), key) != r.end();
}

void Record(const std::string &key)
{
    if (IsRecorded(key))
        return;
    std::error_code ec;
    fs::create_directories(RecordFile().parent_path(), ec);
    std::ofstream f(RecordFile(), std::ios::app);
    f << key << "\n";
    AddLine("recorded as installed by the launcher: " + key);
}

void Unrecord(const std::string &key)
{
    std::vector<std::string> r = Recorded();
    r.erase(std::remove(r.begin(), r.end(), key), r.end());
    std::ofstream f(RecordFile(), std::ios::trunc);
    for (const std::string &l : r)
        f << l << "\n";
}

// ---------------------------------------------------------------------------------------------------------------------
// Build tools: when something the build needs is missing, the launcher gets it (asked for, not silently: Windows shows
// its permission prompt for each installer, macOS its own installer windows). Windows: winget installs Git, Visual
// Studio Build Tools (C++ with clang) and the Vulkan SDK; vcpkg is cloned. macOS: Apple's Command Line Tools installer
// and Homebrew's installer in a Terminal window (it needs the Mac password); build_local.sh installs the rest with brew.

void Progress(const std::string &msg, float p, const std::string &label)
{
    SetState(State::Working, msg, p, label);
}

#if defined(_WIN32)
std::string EnvVar(const char *name)
{
    char buf[32768];
    const DWORD n = GetEnvironmentVariableA(name, buf, sizeof(buf));
    return n > 0 && n < sizeof(buf) ? std::string(buf, n) : std::string();
}

void PrependPath(const std::string &dir)
{
    std::error_code ec;
    if (!fs::exists(dir, ec))
        return;
    const std::string path = EnvVar("PATH");
    if (path.find(dir) == std::string::npos)
        SetEnvironmentVariableA("PATH", (dir + ";" + path).c_str());
}

bool HaveCommand(const std::string &cmd)
{
    std::string out;
    return Run(cmd, "", &out) == 0;
}

bool Winget(const std::string &id, const std::string &extra = {})
{
    AddLine("installing " + id + " with winget (Windows asks for permission)");
    const int rc = Run("winget install --id " + id + " -e --silent --accept-package-agreements --accept-source-agreements "
                       "--disable-interactivity " + extra, "");
    // winget: 0 = installed, -1978335189 (0x8A15002B) = already installed / no newer version
    if (rc == 0)
        Record("winget:" + id);
    return rc == 0 || rc == -1978335189;
}

std::string VsWhere()
{
    const std::string pf86 = EnvVar("ProgramFiles(x86)");
    const fs::path p = fs::path(pf86.empty() ? "C:\\Program Files (x86)" : pf86) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe";
    std::error_code ec;
    return fs::exists(p, ec) ? p.string() : std::string();
}

// the installation that has the C++ x64 tools (and whether it has clang too)
std::string VsInstall(bool needClang)
{
    const std::string vswhere = VsWhere();
    if (vswhere.empty())
        return {};
    std::string out;
    std::string req = " -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64";
    if (needClang)
        req += " Microsoft.VisualStudio.Component.VC.Llvm.Clang";
    Run(Quote(vswhere) + " -latest -products *" + req + " -property installationPath", "", &out);
    return Trim(out);
}

// runs a program elevated (the Windows permission prompt) and waits for it
int RunElevated(const std::string &exe, const std::string &params)
{
    AddLine("> (as administrator) " + exe + " " + params);
    SHELLEXECUTEINFOA sei = {};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = "runas";
    sei.lpFile = exe.c_str();
    sei.lpParameters = params.c_str();
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExA(&sei) || !sei.hProcess)
        return -1;
    WaitForSingleObject(sei.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(sei.hProcess, &code);
    CloseHandle(sei.hProcess);
    return static_cast<int>(code);
}

const char *kVsComponents = "--add Microsoft.VisualStudio.Workload.VCTools --includeRecommended "
                            "--add Microsoft.VisualStudio.Component.VC.Tools.x86.x64 "
                            "--add Microsoft.VisualStudio.Component.VC.Llvm.Clang "
                            "--add Microsoft.VisualStudio.Component.VC.Llvm.ClangToolset "
                            "--add Microsoft.VisualStudio.Component.VC.CMake.Project";

std::string VcpkgRoot(const std::string &vsDir = {})
{
    std::error_code ec;
    const std::string userProfile = EnvVar("USERPROFILE");
    std::vector<std::string> candidates = {
        EnvVar("VCPKG_ROOT"),
        EnvVar("VCPKG_INSTALLATION_ROOT"),
        "C:\\vcpkg",
        "C:\\src\\vcpkg",
        userProfile.empty() ? std::string() : userProfile + "\\vcpkg",
        vsDir.empty() ? std::string() : vsDir + "\\VC\\vcpkg",
        "C:\\Program Files\\Microsoft Visual Studio\\2022\\BuildTools\\VC\\vcpkg",
        "C:\\Program Files\\Microsoft Visual Studio\\2022\\Community\\VC\\vcpkg",
        "C:\\Program Files\\Microsoft Visual Studio\\2022\\Professional\\VC\\vcpkg",
        "C:\\Program Files\\Microsoft Visual Studio\\2022\\Enterprise\\VC\\vcpkg",
    };
    for (const std::string &dir : candidates)
        if (!dir.empty() && fs::exists(fs::path(dir) / "vcpkg.exe", ec))
            return dir;
    return {};
}

bool EnsureGit()
{
    if (HaveCommand("git --version"))
        return true;
    PrependPath("C:\\Program Files\\Git\\cmd");
    if (HaveCommand("git --version"))
        return true;
    Progress("Installing Git (Windows will ask for permission)...", 0.05f, "Installing Git...");
    if (!HaveCommand("winget --version"))
    {
        AddLine("winget (App Installer) is missing: install Git from https://git-scm.com");
        return false;
    }
    Winget("Git.Git");
    PrependPath("C:\\Program Files\\Git\\cmd");
    return HaveCommand("git --version");
}

bool EnsureBuildTools()
{
    if (!EnsureGit())
    {
        SetState(State::Failed, "Git could not be installed. Install it from git-scm.com, then try again.");
        return false;
    }
    const bool winget = HaveCommand("winget --version");
    // Visual Studio Build Tools: the C++ x64 tools, the Windows SDK, CMake / Ninja and clang-cl
    if (VsInstall(true).empty())
    {
        const std::string partial = VsInstall(false);
        Progress("Installing the C++ build tools (Windows will ask for permission; this download is a few GB)...", 0.06f,
                 "Installing Visual Studio Build Tools...");
        const std::string vswhere = VsWhere();
        if (!partial.empty() && !vswhere.empty())
        {
            // Visual Studio is there without clang: add the components to it
            const fs::path setup = fs::path(vswhere).parent_path() / "setup.exe";
            RunElevated(setup.string(), "modify --installPath " + Quote(partial) + " " + kVsComponents +
                                            " --passive --norestart --wait");
        }
        else if (winget)
            Winget("Microsoft.VisualStudio.2022.BuildTools",
                   std::string("--override \"--wait --passive --norestart ") + kVsComponents + "\"");
        if (VsInstall(true).empty())
        {
            SetState(State::Failed, "The C++ build tools are not installed. Install Visual Studio 2022 Build Tools "
                                    "with 'Desktop development with C++' and 'C++ Clang tools', then try again.");
            return false;
        }
    }
    const std::string vsPath = VsInstall(true);
    AddLine("C++ build tools: " + vsPath);
    // vcpkg (the build's libraries: SDL3, ffmpeg)
    std::string vcpkg = VcpkgRoot(vsPath);
    if (vcpkg.empty())
    {
        Progress("Downloading vcpkg...", 0.08f, "Installing vcpkg...");
        const std::string userProfile = EnvVar("USERPROFILE");
        const std::string dir = (userProfile.empty() ? std::string("C:") : userProfile) + "\\vcpkg";
        std::error_code ec;
        if (fs::exists(dir, ec) && !fs::exists(fs::path(dir) / "bootstrap-vcpkg.bat", ec))
            fs::remove_all(dir, ec);
        if (!fs::exists(fs::path(dir) / "bootstrap-vcpkg.bat", ec))
            Run("git clone --filter=blob:none https://github.com/microsoft/vcpkg " + Quote(dir), "");
        if (fs::exists(fs::path(dir) / "bootstrap-vcpkg.bat", ec))
        {
            Record("dir:" + dir);
            Run(Quote(dir + "\\bootstrap-vcpkg.bat") + " -disableMetrics", dir);
        }
        vcpkg = VcpkgRoot(vsPath);
        if (vcpkg.empty())
        {
            SetState(State::Failed, "vcpkg could not be set up (see the log below).");
            return false;
        }
    }
    SetEnvironmentVariableA("VCPKG_ROOT", vcpkg.c_str());
    AddLine("vcpkg: " + vcpkg);
    // the Vulkan SDK (the Vulkan renderer; the build works without it, with Direct3D 9 only)
    {
        std::error_code ec;
        auto newestSdk = [&ec]() -> std::string {
            std::string best;
            for (const auto &e : fs::directory_iterator("C:\\VulkanSDK", ec))
                if (e.is_directory(ec) && fs::exists(e.path() / "Lib" / "vulkan-1.lib", ec) && e.path().string() > best)
                    best = e.path().string();
            return best;
        };
        if (EnvVar("VULKAN_SDK").empty() && newestSdk().empty() && winget)
        {
            Progress("Installing the Vulkan SDK (for the Vulkan renderer)...", 0.09f, "Installing Vulkan SDK...");
            if (!Winget("KhronosGroup.VulkanSDK"))
                AddLine("the Vulkan SDK did not install: the build continues with Direct3D 9 only");
        }
        if (EnvVar("VULKAN_SDK").empty() && !newestSdk().empty())
            SetEnvironmentVariableA("VULKAN_SDK", newestSdk().c_str());
        const std::string vkSdk = EnvVar("VULKAN_SDK");
        if (!vkSdk.empty())
            AddLine("Vulkan SDK: " + vkSdk);
    }
    // Python: builds the game's own DXVK (tools\windows\build_dxvk.ps1: shaders compiled in the background on the
    // Vulkan renderer); without it the official DXVK is used. A fresh install is not on this process's PATH yet.
    {
        const std::string local = EnvVar("LOCALAPPDATA");
        const std::string pf = EnvVar("ProgramFiles");
        auto addPythonDirs = [&local, &pf]() {
            PrependPath(local + "\\Programs\\Python\\Launcher");
            std::error_code ec;
            for (const std::string &root : { local + "\\Programs\\Python", pf.empty() ? std::string("C:\\Program Files") : pf })
                for (const auto &e : fs::directory_iterator(root, ec))
                    if (e.is_directory(ec) && fs::exists(e.path() / "python.exe", ec))
                        PrependPath(e.path().string());
        };
        addPythonDirs();
        if (!HaveCommand("py -3 --version") && !HaveCommand("python --version") && winget)
        {
            Progress("Installing Python (to build the Vulkan renderer's DXVK)...", 0.095f, "Installing Python...");
            if (Winget("Python.Python.3.12", "--scope user"))
                addPythonDirs();
            else
                AddLine("Python did not install: the official DXVK is used (shaders compile as first drawn)");
        }
    }
    return true;
}
#elif defined(__APPLE__)
bool HaveCommand(const std::string &cmd)
{
    std::string out;
    return Run(cmd + " >/dev/null 2>&1", "", &out) == 0;
}

void AddBrewToPath()
{
    // a launcher started from Finder has a minimal PATH
    std::string path = getenv("PATH") ? getenv("PATH") : "/usr/bin:/bin:/usr/sbin:/sbin";
    for (const char *dir : { "/usr/local/bin", "/opt/homebrew/bin" })
        if (path.find(dir) == std::string::npos)
            path = std::string(dir) + ":" + path;
    setenv("PATH", path.c_str(), 1);
}

// polls a check every few seconds while an installer the player runs finishes (up to 45 minutes)
bool WaitFor(const std::string &check, const std::string &msg, const std::string &label)
{
    for (int i = 0; i < 45 * 12; ++i)
    {
        if (HaveCommand(check))
            return true;
        Progress(msg, 0.05f, label);
        std::this_thread::sleep_for(std::chrono::seconds(5));
    }
    return HaveCommand(check);
}

bool EnsureBuildTools()
{
    AddBrewToPath();
    // Apple's Command Line Tools: the compiler, git, make
    if (!HaveCommand("xcode-select -p"))
    {
        Record("clt");
        Run("xcode-select --install", "");
        if (!WaitFor("xcode-select -p",
                     "Install Apple's Command Line Developer Tools in the window that opened, then this continues...",
                     "Waiting for the Command Line Tools..."))
        {
            SetState(State::Failed, "The Command Line Tools are not installed. Run 'xcode-select --install', then try again.");
            return false;
        }
    }
    // Homebrew (CMake, Ninja, SDL3, ffmpeg, MoltenVK...: build_local.sh installs those with it)
    if (!HaveCommand("command -v brew"))
    {
        Record("homebrew");
        Run("osascript -e 'tell application \"Terminal\" to activate' -e 'tell application \"Terminal\" to do script "
            "\"/bin/bash -c \\\"$(curl -fsSL https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh)\\\"\"'",
            "");
        if (!WaitFor("command -v brew",
                     "Finish installing Homebrew in the Terminal window (it asks for your Mac password), then this continues...",
                     "Waiting for Homebrew..."))
        {
            SetState(State::Failed, "Homebrew is not installed. Install it from brew.sh, then try again.");
            return false;
        }
    }
    return true;
}

bool EnsureGit()
{
    AddBrewToPath();
    if (HaveCommand("git --version"))
        return true;
    // /usr/bin/git is Apple's: it needs the Command Line Tools
    return EnsureBuildTools() && HaveCommand("git --version");
}
#else
// Linux (Ubuntu / Debian, WSL2 included): the distribution's packages, installed with apt through pkexec (the
// system's own password prompt); without pkexec (WSL, no desktop polkit agent) the player runs the build script with
// --install-deps in a terminal. The list matches tools/linux/build_local.sh.
const char *kLinuxPackages = "build-essential clang lld cmake ninja-build meson pkg-config git zip patchelf glslang-tools python3 "
    "libvulkan-dev libshaderc-dev libavcodec-dev libavformat-dev libavutil-dev libswscale-dev libswresample-dev libvpx-dev "
    "libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxi-dev libxss-dev libxfixes-dev libxkbcommon-dev "
    "libwayland-dev wayland-protocols libdecor-0-dev libegl-dev libgl-dev libdrm-dev libgbm-dev "
    "libasound2-dev libpulse-dev libpipewire-0.3-dev libudev-dev libdbus-1-dev libibus-1.0-dev";

bool HaveCommand(const std::string &cmd)
{
    std::string out;
    return Run(cmd + " >/dev/null 2>&1", "", &out) == 0;
}

void AddBrewToPath()
{
}

bool LinuxToolsPresent()
{
    return HaveCommand("command -v clang++ && command -v cmake && command -v ninja && command -v meson && command -v git && "
                       "pkg-config --exists libavcodec libavformat libswscale libswresample vpx");
}

bool EnsureBuildTools()
{
    if (LinuxToolsPresent())
        return true;
    if (HaveCommand("command -v apt-get") && HaveCommand("command -v pkexec"))
    {
        Progress("Installing the build packages (your system asks for your password)...", 0.05f,
                 "Installing build packages...");
        Record("apt");
        Run(std::string("pkexec sh -c 'apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y ") +
                kLinuxPackages + "'",
            "");
        if (LinuxToolsPresent())
            return true;
    }
    SetState(State::Failed, "The build packages are missing. In a terminal, run: " +
                                (fs::path(FindSource()) / "tools" / "linux" / "build_local.sh").string() +
                                " --install-deps");
    return false;
}

bool EnsureGit()
{
    return HaveCommand("git --version");
}
#endif

// the portable game folder each platform's build script fills (build\win-x64 on Windows)
const char *RunDirName()
{
#if defined(_WIN32)
    return "win-x64";
#elif defined(__APPLE__)
    return "macos-arm64";
#else
    return "linux-x64";
#endif
}

bool HasGit(const std::string &dir)
{
    std::error_code ec;
    return fs::exists(fs::path(dir) / ".git", ec);
}

#if BO1L_PREBUILT
bool Replace(const fs::path &from, const fs::path &to); // (below)
// the package for this device and the releases that carry it: the Steam Frame's (arm64) "frame-<channel>", x86_64
// Linux's (SteamOS, any distribution) "linux-<channel>"
#if defined(__aarch64__)
const char *const kFrameAsset = "BOZportable-linux-arm64.tar.gz";
const char *const kReleasePrefix = "frame-";
#else
const char *const kFrameAsset = "BOZportable-linux-x64.tar.gz";
const char *const kReleasePrefix = "linux-";
#endif

// "owner/repo" of the repository URL (https://github.com/owner/repo(.git))
std::string RepoSlug()
{
    std::string u = g_repoUrl;
    const std::string host = "github.com/";
    const size_t at = u.find(host);
    if (at != std::string::npos)
        u = u.substr(at + host.size());
    if (u.size() > 4 && u.compare(u.size() - 4, 4, ".git") == 0)
        u.resize(u.size() - 4);
    while (!u.empty() && u.back() == '/')
        u.pop_back();
    return u;
}

// a JSON string's value after "key": (the first from `from`), its escapes undone; empty if none
std::string JsonString(const std::string &j, const std::string &key, size_t from = 0, size_t *end = nullptr)
{
    const std::string k = "\"" + key + "\"";
    size_t at = j.find(k, from);
    if (at == std::string::npos)
        return {};
    at = j.find(':', at + k.size());
    if (at == std::string::npos)
        return {};
    at = j.find_first_not_of(" \t\r\n", at + 1);
    if (at == std::string::npos || j[at] != '"')
        return {};
    std::string v;
    size_t i = at + 1;
    for (; i < j.size() && j[i] != '"'; ++i)
    {
        if (j[i] == '\\' && i + 1 < j.size())
        {
            const char c = j[++i];
            if (c == 'n')
                v += '\n';
            else if (c == 'r')
                ;
            else if (c == 't')
                v += '\t';
            else if (c == 'u' && i + 4 < j.size())
            {
                const int cp = (int)strtol(j.substr(i + 1, 4).c_str(), nullptr, 16);
                v += cp < 0x80 ? (char)cp : '?';
                i += 4;
            }
            else
                v += c;
        }
        else
            v += j[i];
    }
    if (end)
        *end = i;
    return v;
}

// the channel's release (its JSON) from GitHub's API
bool FrameRelease(std::string &json)
{
    json.clear();
    const std::string url = "https://api.github.com/repos/" + RepoSlug() + "/releases/tags/" + kReleasePrefix + Branch();
    return Run("curl -fsSL --max-time 30 -H \"Accept: application/vnd.github+json\" " + Quote(url), "", &json) == 0 &&
           json.find("\"tag_name\"") != std::string::npos;
}

std::string InstalledCommit()
{
    std::ifstream f(fs::path(g_gameDir) / "SOURCE_COMMIT");
    std::string c;
    std::getline(f, c);
    return Trim(c);
}

void DoCheckPrebuilt()
{
    SetState(State::Checking, "Checking GitHub for a newer build...", 0.35f, "Checking GitHub...");
    const std::string branch = Branch();
    {
        std::lock_guard<std::mutex> lk(g_mx);
        g_status.sourceDir = "GitHub release " + std::string(kReleasePrefix) + branch + " (prebuilt for this device)";
        g_status.haveSource = true;
        g_status.branch = branch;
    }
    std::string json;
    if (!FrameRelease(json))
    {
        SetState(State::Failed, "Could not reach GitHub, or no build for this device has been published on the '" +
                                    branch + "' channel yet.");
        return;
    }
    // its notes: "commit <sha>", then what changed (a line each)
    const std::string body = JsonString(json, "body");
    std::string remote, changes;
    {
        size_t a = 0;
        while (a < body.size())
        {
            size_t b = body.find('\n', a);
            if (b == std::string::npos)
                b = body.size();
            const std::string line = Trim(body.substr(a, b - a));
            if (remote.empty() && line.compare(0, 7, "commit ") == 0)
                remote = Trim(line.substr(7));
            else if (!line.empty())
                changes += (changes.empty() ? "" : "\n") + line;
            a = b + 1;
        }
    }
    const std::string installed = InstalledCommit();
    const bool same = !remote.empty() && installed.size() >= 7 && remote.compare(0, 7, installed.substr(0, 7)) == 0;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        g_status.localCommit = installed.substr(0, std::min<size_t>(7, installed.size()));
        g_status.remoteCommit = remote.substr(0, std::min<size_t>(7, remote.size()));
        g_status.behind = same || remote.empty() ? 0 : 1;
        g_status.changes = changes;
    }
    if (remote.empty())
        SetState(State::Failed, "The published build doesn't say which commit it is.");
    else if (same)
        SetState(State::UpToDate, "Up to date.");
    else
        SetState(State::UpdateAvailable, "A newer build is available (" + remote.substr(0, 7) + ").");
}

void DoUpdatePrebuilt()
{
    SetState(State::Working, "Finding the build...", 0.05f, "Checking GitHub...");
    std::string json;
    if (!FrameRelease(json))
    {
        SetState(State::Failed, "Could not reach GitHub. Check your connection.");
        return;
    }
    // its asset's download address
    std::string url;
    for (size_t at = 0; (at = json.find("\"browser_download_url\"", at)) != std::string::npos;)
    {
        size_t end = at;
        const std::string u = JsonString(json, "browser_download_url", at, &end);
        if (u.find(kFrameAsset) != std::string::npos)
        {
            url = u;
            break;
        }
        at = end + 1;
    }
    if (url.empty())
    {
        SetState(State::Failed, "The published build has no package for this device.");
        return;
    }
    std::error_code ec;
    const fs::path tmp = fs::temp_directory_path(ec) / "bozportable_frame_update";
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "unpack", ec);
    const fs::path tar = tmp / kFrameAsset;
    SetState(State::Working, "Downloading the update...", 0.15f, "Downloading...");
    if (Run("curl -fL --retry 3 --max-time 1800 -s -o " + Quote(tar.string()) + " " + Quote(url), "") != 0)
    {
        SetState(State::Failed, "The download failed. Check your connection.");
        return;
    }
    SetState(State::Working, "Unpacking...", 0.7f, "Unpacking...");
    // (the package's game folder: at its top, or in its one folder, linux-arm64/)
    fs::path root = tmp / "unpack";
    if (Run("tar -xzf " + Quote(tar.string()) + " -C " + Quote(root.string()), "") == 0 &&
        !fs::exists(root / "BO1Zombies", ec))
        for (const auto &e : fs::directory_iterator(tmp / "unpack", ec))
            if (e.is_directory(ec) && fs::exists(e.path() / "BO1Zombies", ec))
                root = e.path();
    if (!fs::exists(root / "BO1Zombies", ec))
    {
        SetState(State::Failed, "Could not unpack the update.");
        return;
    }
    SetState(State::Working, "Installing...", 0.85f, "Installing update...");
    // every file of the package over the game's (the running ones moved aside first: Replace); what's only the
    // player's (profiles, settings, the game's own files) isn't in it and stays
    int n = 0;
    for (auto it = fs::recursive_directory_iterator(root, ec); !ec && it != fs::recursive_directory_iterator();
         it.increment(ec))
    {
        if (!it->is_regular_file(ec))
            continue;
        const fs::path rel = fs::relative(it->path(), root, ec);
        const fs::path to = fs::path(g_gameDir) / rel;
        fs::create_directories(to.parent_path(), ec);
        if (!Replace(it->path(), to))
        {
            SetState(State::Failed, "Could not install " + rel.string() + ".");
            return;
        }
        ++n;
    }
    for (const char *x : { "BO1Zombies", "Play.sh" })
        fs::permissions(fs::path(g_gameDir) / x,
                        fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec | fs::perms::others_read |
                            fs::perms::others_exec,
                        fs::perm_options::replace, ec);
    fs::remove_all(tmp, ec);
    AddLine("installed " + std::to_string(n) + " files");
    const std::string now = InstalledCommit();
    {
        std::lock_guard<std::mutex> lk(g_mx);
        g_status.localCommit = now.substr(0, std::min<size_t>(7, now.size()));
        g_status.behind = 0;
    }
    SetState(State::Done, "Updated to " + now.substr(0, std::min<size_t>(7, now.size())) +
                              ". Restart the launcher to use it.",
             1.0f, "Update installed");
}
#endif

// prebuilt packages: the Steam Frame always; x86_64 Linux unless the game is in a source checkout of its own (a
// developer's, who builds it)
bool PrebuiltNow()
{
#if BO1L_PREBUILT && defined(__x86_64__)
    return FindSource() == (fs::path(g_gameDir) / "source").string();
#else
    return BO1L_PREBUILT != 0;
#endif
}

void DoCheck()
{
#if BO1L_PREBUILT
    if (PrebuiltNow())
    {
        DoCheckPrebuilt();
        return;
    }
#endif
    SetState(State::Checking, "Checking GitHub for updates...", 0.35f, "Checking GitHub...");
    std::string src = FindSource();
    {
        std::lock_guard<std::mutex> lk(g_mx);
        g_status.sourceDir = src;
        g_status.haveSource = HasGit(src);
    }
    std::string out;
#if !defined(_WIN32)
    AddBrewToPath();
#else
    PrependPath("C:\\Program Files\\Git\\cmd");
#endif
    // a check never installs anything: without Git, downloading the source (which asks) sets the tools up
    if (Run("git --version", "", &out) != 0)
    {
        SetState(State::NoSource, "Git and the build tools are not installed yet. Download the source to set them up "
                                  "(you'll be asked for permission).");
        return;
    }
    if (!HasGit(src))
    {
        SetState(State::NoSource, "No copy of the source yet. Download it to update from GitHub.");
        return;
    }
    // the channel's branch, fetched by name (also when this checkout was made from another branch)
    const std::string branch = Branch();
    const std::string remoteRef = "refs/remotes/origin/" + branch;
    if (Run("git fetch --quiet origin +refs/heads/" + branch + ":" + remoteRef, src) != 0)
    {
        SetState(State::Failed, "Could not reach GitHub (or it has no '" + branch + "' branch). Check your connection.");
        return;
    }
    out.clear();
    Run("git rev-parse --short HEAD", src, &out);
    const std::string local = Trim(out);
    out.clear();
    Run("git rev-parse --short " + remoteRef, src, &out);
    const std::string remote = Trim(out);
    out.clear();
    Run("git rev-list --count HEAD.." + remoteRef, src, &out);
    int behind = atoi(Trim(out).c_str());
    out.clear();
    Run("git log \"--format=%h  %s\" -n 8 HEAD.." + remoteRef, src, &out);
    // a different commit that is not simply newer (another channel, or history GitHub rewrote) is an update too
    if (behind == 0 && !local.empty() && local != remote)
    {
        behind = 1;
        out = "Switches this copy to the '" + branch + "' branch as GitHub has it (" + remote + ").";
    }
    // the source is current but the game was built from something else (an update whose build failed or was stopped):
    // offer the rebuild
    if (behind == 0 && !local.empty())
    {
        std::ifstream f(fs::path(g_gameDir) / "SOURCE_COMMIT");
        std::string installed;
        std::getline(f, installed);
        installed = Trim(installed);
        if (installed.size() >= 7 && installed.compare(0, local.size(), local) != 0)
        {
            behind = 1;
            out = "The installed game (" + installed.substr(0, 7) + ") was not built from this source (" + local +
                  "): an earlier update did not finish. Update and Rebuild builds it.";
        }
    }
    {
        std::lock_guard<std::mutex> lk(g_mx);
        g_status.localCommit = local;
        g_status.remoteCommit = remote;
        g_status.behind = behind;
        g_status.branch = branch;
        g_status.changes = Trim(out);
    }
    if (behind > 0)
        SetState(State::UpdateAvailable, std::to_string(behind) + " update(s) available.");
    else
        SetState(State::UpToDate, "Up to date.");
}

void DoClone()
{
    const std::string src = (fs::path(g_gameDir) / "source").string();
    SetState(State::Working, "Checking the build tools...", 0.04f, "Checking build tools...");
    if (!EnsureBuildTools())
        return; // EnsureBuildTools said why
    SetState(State::Working, "Downloading the source from GitHub...", 0.25f, "Cloning repository...");
    if (Run("git clone --branch " + Branch() + " " + Quote(g_repoUrl) + " " + Quote(src), g_gameDir) != 0)
    {
        SetState(State::Failed, "Could not download the source from " + g_repoUrl + ". Check your connection.", 0.0f);
        return;
    }
    SetState(State::Working, "Checking downloaded source...", 0.90f, "Verifying checkout...");
    DoCheck();
}

// copies a file over one that may be in use: the old one is moved aside first (Windows can rename a running exe;
// macOS kills a process whose binary is overwritten in place, so the old inode must be unlinked, not written)
bool Replace(const fs::path &from, const fs::path &to)
{
    std::error_code ec;
    if (fs::exists(to, ec))
    {
        const fs::path old = to.string() + ".old";
        fs::remove(old, ec);
        fs::rename(to, old, ec);
        if (ec)
        {
            AddLine("could not move " + to.string() + " aside: " + ec.message());
            return false;
        }
    }
    fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
    if (ec)
    {
        AddLine("could not copy " + from.string() + ": " + ec.message());
        return false;
    }
#if !defined(_WIN32)
    fs::permissions(to, fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec | fs::perms::others_read |
                            fs::perms::others_exec,
                    ec);
#endif
    return true;
}

void DoUpdate()
{
#if BO1L_PREBUILT
    if (PrebuiltNow())
    {
        DoUpdatePrebuilt();
        return;
    }
#endif
    const std::string src = FindSource();
    if (!HasGit(src))
    {
        SetState(State::Failed, "No source checkout found.");
        return;
    }
    // the build's tools first: what is missing is installed (with the player's permission)
    SetState(State::Working, "Checking the build tools...", 0.04f, "Checking build tools...");
    if (!EnsureBuildTools())
        return; // EnsureBuildTools said why
    SetState(State::Working, "Downloading the update...", 0.10f, "Fetching from GitHub...");
    const std::string branch = Branch();
    const std::string remoteRef = "refs/remotes/origin/" + branch;
    std::string changed;
    Run("git status --porcelain --untracked-files=no", src, &changed);
    // files whose only difference is line endings (an editor or a copy that wrote CRLF) are not real changes: the
    // checkout below rewrites them
    bool eolOnly = false;
    if (!Trim(changed).empty())
    {
        eolOnly = Run("git diff --quiet --ignore-cr-at-eol HEAD", src) == 0;
        if (!eolOnly)
        {
            SetState(State::Failed, "The source folder has local changes (" + src + "): commit or discard them, then update.");
            return;
        }
        AddLine("local differences are line endings only; replacing them");
    }
    // move the checkout to the channel's branch as GitHub has it: a plain fast-forward, a switch of channel, or history
    // that was rewritten on GitHub
    if (Run("git fetch --quiet origin +refs/heads/" + branch + ":" + remoteRef, src) != 0 ||
        Run(std::string("git checkout --quiet ") + (eolOnly ? "--force " : "") + "-B " + branch + " " + remoteRef, src) != 0)
    {
        SetState(State::Failed, "Could not download the '" + branch + "' branch. See the log below.");
        return;
    }
    Run("git branch --quiet --set-upstream-to=origin/" + branch + " " + branch, src);
    std::string out;
    Run("git rev-parse HEAD", src, &out);
    const std::string commit = Trim(out);
    SetState(State::Working, "Building (this takes a few minutes)...", 0.25f, "Configuring & building...");
    std::error_code ec;
#if defined(_WIN32)
    {
        // building in place: the running game exe cannot be overwritten, but it can be renamed
        const fs::path built0 = fs::path(src) / "build" / "win-x64";
        if (fs::exists(built0, ec) && fs::equivalent(built0, fs::path(g_gameDir), ec))
        {
            const fs::path exe = fs::path(g_gameDir) / "BO1Zombies.exe";
            fs::remove(exe.string() + ".old", ec);
            fs::rename(exe, exe.string() + ".old", ec);
            fs::copy_file(exe.string() + ".old", exe, ec); // the build replaces this copy
        }
    }
    if (Run("powershell -NoProfile -ExecutionPolicy Bypass -File " + Quote((fs::path(src) / "build-win64.ps1").string()) +
                " -InstallVcpkgPackages",
            src) != 0)
    {
        SetState(State::Failed, "The build failed. See the log below.");
        return;
    }
    const fs::path built = fs::path(src) / "build" / "win-x64";
    if (!fs::exists(built / "BO1Zombies.exe", ec))
    {
        SetState(State::Failed, "The build did not produce BO1Zombies.exe.");
        return;
    }
    SetState(State::Working, "Installing...", 0.92f, "Installing update...");
    if (!fs::equivalent(built, fs::path(g_gameDir), ec))
    {
        for (const auto &e : fs::directory_iterator(built, ec))
        {
            const std::string ext = e.path().extension().string();
            if (ext == ".exe" || ext == ".dll")
                if (!Replace(e.path(), fs::path(g_gameDir) / e.path().filename()))
                {
                    SetState(State::Failed, "Could not install the new build.");
                    return;
                }
        }
        // DXVK (the Vulkan renderer) lives in its own subfolder
        if (fs::is_directory(built / "dxvk", ec))
        {
            fs::create_directories(fs::path(g_gameDir) / "dxvk", ec);
            for (const auto &e : fs::directory_iterator(built / "dxvk", ec))
                if (e.is_regular_file(ec))
                    Replace(e.path(), fs::path(g_gameDir) / "dxvk" / e.path().filename());
        }
    }
#elif defined(__APPLE__)
    const fs::path zip = fs::temp_directory_path(ec) / "bozportable_update.zip";
    const fs::path unpack = fs::temp_directory_path(ec) / "bozportable_update";
    // the formulas build_local.sh installs (and their dependencies) are recorded, for Uninstall Build Tools
    auto formulas = []() {
        std::string out;
        Run("brew list --formula -1", "", &out);
        std::vector<std::string> v;
        size_t a = 0;
        while (a < out.size())
        {
            size_t b = out.find('\n', a);
            if (b == std::string::npos)
                b = out.size();
            const std::string f = Trim(out.substr(a, b - a));
            if (!f.empty())
                v.push_back(f);
            a = b + 1;
        }
        return v;
    };
    const std::vector<std::string> before = formulas();
    const int buildRc = Run("bash " + Quote((fs::path(src) / "tools" / "macos" / "build_local.sh").string()) + " " +
                                Quote(zip.string()),
                            src);
    if (!before.empty())
        for (const std::string &f : formulas())
            if (std::find(before.begin(), before.end(), f) == before.end())
                Record("brew:" + f);
    if (buildRc != 0)
    {
        SetState(State::Failed, "The build failed. See the log below.");
        return;
    }
    fs::remove_all(unpack, ec);
    fs::create_directories(unpack, ec);
    if (Run("unzip -q -o " + Quote(zip.string()) + " -d " + Quote(unpack.string()), "") != 0)
    {
        SetState(State::Failed, "Could not unpack the new build.");
        return;
    }
    SetState(State::Working, "Installing...", 0.92f, "Installing update...");
    fs::path stage;
    for (const auto &e : fs::directory_iterator(unpack, ec))
        if (e.is_directory() && fs::exists(e.path() / "BO1Zombies", ec))
            stage = e.path();
    if (stage.empty() || !Replace(stage / "BO1Zombies", fs::path(g_gameDir) / "BO1Zombies"))
    {
        SetState(State::Failed, "Could not install the new build.");
        return;
    }
    fs::create_directories(fs::path(g_gameDir) / "lib", ec);
    for (const auto &e : fs::directory_iterator(stage / "lib", ec))
        Replace(e.path(), fs::path(g_gameDir) / "lib" / e.path().filename());
    if (fs::exists(stage / "Play.command", ec))
        Replace(stage / "Play.command", fs::path(g_gameDir) / "Play.command");
#else
    // Linux: tools/linux/build_local.sh fills build/linux-x64 (the program, lib/ with SDL3 and DXVK-Native, Play.sh)
    if (Run("bash " + Quote((fs::path(src) / "tools" / "linux" / "build_local.sh").string()), src) != 0)
    {
        SetState(State::Failed, "The build failed. See the log below.");
        return;
    }
    const fs::path built = fs::path(src) / "build" / "linux-x64";
    if (!fs::exists(built / "BO1Zombies", ec))
    {
        SetState(State::Failed, "The build did not produce the game.");
        return;
    }
    SetState(State::Working, "Installing...", 0.92f, "Installing update...");
    if (!fs::equivalent(built, fs::path(g_gameDir), ec))
    {
        if (!Replace(built / "BO1Zombies", fs::path(g_gameDir) / "BO1Zombies"))
        {
            SetState(State::Failed, "Could not install the new build.");
            return;
        }
        fs::create_directories(fs::path(g_gameDir) / "lib", ec);
        for (const auto &e : fs::directory_iterator(built / "lib", ec))
            Replace(e.path(), fs::path(g_gameDir) / "lib" / e.path().filename());
        if (fs::exists(built / "Play.sh", ec))
            Replace(built / "Play.sh", fs::path(g_gameDir) / "Play.sh");
    }
#endif
    // the data that ships with the game (the build script stages it in its own folder only): data\main -> main (the
    // imported retail files there are left alone), the bundled mods, localization.txt
    {
        const fs::path game = fs::path(g_gameDir);
        if (!fs::equivalent(fs::path(src) / "build" / RunDirName(), game, ec))
        {
            const auto opts = fs::copy_options::recursive | fs::copy_options::overwrite_existing;
            if (fs::is_directory(fs::path(src) / "data" / "main", ec))
            {
                fs::create_directories(game / "main", ec);
                fs::copy(fs::path(src) / "data" / "main", game / "main", opts, ec);
                if (ec)
                    AddLine("could not copy data/main: " + ec.message());
            }
            ec.clear();
            if (fs::is_directory(fs::path(src) / "mods", ec))
            {
                fs::create_directories(game / "mods", ec);
                fs::copy(fs::path(src) / "mods", game / "mods", opts, ec);
                if (ec)
                    AddLine("could not copy mods: " + ec.message());
            }
            ec.clear();
            if (fs::exists(fs::path(src) / "localization.txt", ec))
                fs::copy_file(fs::path(src) / "localization.txt", game / "localization.txt",
                              fs::copy_options::overwrite_existing, ec);
            ec.clear();
        }
    }
    {
        std::ofstream f(fs::path(g_gameDir) / "SOURCE_COMMIT", std::ios::trunc);
        f << commit << "\n";
    }
    {
        std::lock_guard<std::mutex> lk(g_mx);
        g_status.localCommit = commit.substr(0, 7);
        g_status.behind = 0;
    }
    SetState(State::Done, "Updated. Restart the launcher to use the new version.", 1.0f, "Complete");
}

void Launch(void (*fn)())
{
    if (g_worker.joinable())
    {
        {
            std::lock_guard<std::mutex> lk(g_mx);
            if (g_status.state == State::Checking || g_status.state == State::Working)
                return;
        }
        g_worker.join();
    }
    {
        std::lock_guard<std::mutex> lk(g_mx);
        g_status.lines.clear();
    }
    g_worker = std::thread(fn);
}
} // namespace

void Init(const std::string &gameDir, const std::string &exePath, const std::string &repoUrl, void (*log)(const char *))
{
    g_gameDir = gameDir;
    g_exePath = exePath;
    g_repoUrl = repoUrl;
    g_log = log;
    // a source folder made by another user account, or on a drive without ownership (exFAT, a network share): git
    // refuses it ("dubious ownership") and every check failed as if GitHub could not be reached. Allowed for the git
    // commands this launcher runs (command-line scope config, which git honours for safe.directory).
#if defined(_WIN32)
    SetEnvironmentVariableA("GIT_CONFIG_COUNT", "1");
    SetEnvironmentVariableA("GIT_CONFIG_KEY_0", "safe.directory");
    SetEnvironmentVariableA("GIT_CONFIG_VALUE_0", "*");
#else
    setenv("GIT_CONFIG_COUNT", "1", 1);
    setenv("GIT_CONFIG_KEY_0", "safe.directory", 1);
    setenv("GIT_CONFIG_VALUE_0", "*", 1);
#endif
    // leftovers of the last update (the old game files moved aside while they were running)
    std::error_code ec;
    for (const auto &e : fs::directory_iterator(fs::path(gameDir), ec))
        if (e.path().extension() == ".old")
            fs::remove(e.path(), ec);
    for (const auto &e : fs::directory_iterator(fs::path(gameDir) / "lib", ec))
        if (e.path().extension() == ".old")
            fs::remove(e.path(), ec);
    std::lock_guard<std::mutex> lk(g_mx);
    g_status.sourceDir = FindSource();
    g_status.haveSource = HasGit(g_status.sourceDir);
}

void SetChannel(const std::string &branch)
{
    std::lock_guard<std::mutex> lk(g_mx);
    g_branch = branch.empty() ? "main" : branch;
}

std::string Channel()
{
    return Branch();
}

void Shutdown()
{
    if (g_worker.joinable())
        g_worker.join();
    if (g_toolsThread.joinable())
        g_toolsThread.join();
}

bool Prebuilt()
{
    return PrebuiltNow();
}

void Check()
{
    Launch(DoCheck);
}

void DownloadSource()
{
    Launch([] {
        DoClone();
        ScanTools();
    });
}

void UpdateAndBuild()
{
    Launch([] {
        DoUpdate();
        ScanTools();
    });
}

void InstallBuildTools()
{
    Launch([] {
        SetState(State::Working, "Checking the build tools...", 0.04f, "Checking build tools...");
        if (EnsureBuildTools())
        {
            AddLine("build tools are ready");
            DoCheck();
        }
        ScanTools();
    });
}

namespace
{
std::string LowerStr(std::string s)
{
    for (char &c : s)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

std::string Timestamp()
{
    const std::time_t now = std::time(nullptr);
    std::tm tm = {};
#if defined(_WIN32)
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%04d%02d%02d-%02d%02d%02d", tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                  tm.tm_hour, tm.tm_min, tm.tm_sec);
    return buf;
}

fs::path DesktopDir()
{
#if defined(__ANDROID__)
    return fs::path(g_gameDir); // (no desktop: the BOZportable folder, which a file manager shows)
#elif defined(_WIN32)
    char buf[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathA(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, 0, buf)) && buf[0])
        return fs::path(buf);
    const std::string home = EnvVar("USERPROFILE");
    return home.empty() ? fs::path("C:\\Users\\Public\\Desktop") : fs::path(home) / "Desktop";
#else
    const char *home = getenv("HOME");
    return fs::path(home ? home : "/tmp") / "Desktop";
#endif
}

bool IsExcludedCleanFile(const fs::path &p)
{
    const std::string name = LowerStr(p.filename().string());
    const std::string ext = LowerStr(p.extension().string());
    if (ext == ".log" || ext == ".prev" || ext == ".dmp" || ext == ".old" || ext == ".tmp" || ext == ".bak" ||
        ext == ".cfg" || ext == ".ini")
        return true;
    return name == "missingasset.csv" || name == "shaders_compiled.txt" || name == "shader_progress.txt";
}

void DoUninstallBuildTools()
{
    // only what this launcher installed (launcher/buildtools_installed.txt) is removed: a tool that was there before
    // (Visual Studio, Git, Python, Homebrew packages the player uses for other things) is left alone
    Progress("Uninstalling build tools...", 0.10f, "Removing build tools...");
    std::error_code ec;
    const std::vector<std::string> recorded = Recorded();
    int removed = 0;
    auto removeDir = [&](const std::string &dir) {
        if (dir.empty() || !fs::exists(dir, ec))
            return;
        AddLine("removing " + dir + "...");
        fs::remove_all(dir, ec);
        if (ec)
            AddLine("could not remove " + dir + ": " + ec.message());
        else
            ++removed;
        ec.clear();
    };
#if defined(_WIN32)
    // vcpkg: the copy the launcher cloned (older launchers cloned it to %USERPROFILE%\vcpkg without a record), and
    // vcpkg's download / binary caches the build filled
    const std::string userVcpkg = EnvVar("USERPROFILE").empty() ? std::string() : EnvVar("USERPROFILE") + "\\vcpkg";
    for (const std::string &r : recorded)
        if (r.rfind("dir:", 0) == 0)
        {
            removeDir(r.substr(4));
            Unrecord(r);
        }
    if (!userVcpkg.empty() && fs::exists(fs::path(userVcpkg) / "bootstrap-vcpkg.bat", ec))
        removeDir(userVcpkg);
    if (!EnvVar("LOCALAPPDATA").empty())
        removeDir(EnvVar("LOCALAPPDATA") + "\\vcpkg");
    if (EnvVar("VCPKG_ROOT") == userVcpkg)
        SetEnvironmentVariableA("VCPKG_ROOT", nullptr);

    struct Pkg
    {
        const char *id;
        const char *name;
        float prog;
    };
    const Pkg pkgs[] = {
        { "Microsoft.VisualStudio.2022.BuildTools", "Visual Studio Build Tools", 0.30f },
        { "KhronosGroup.VulkanSDK", "the Vulkan SDK", 0.55f },
        { "Python.Python.3.12", "Python", 0.75f },
        { "Git.Git", "Git", 0.90f },
    };
    const bool winget = HaveCommand("winget --version");
    for (const Pkg &pkg : pkgs)
    {
        const std::string key = std::string("winget:") + pkg.id;
        if (std::find(recorded.begin(), recorded.end(), key) == recorded.end())
        {
            AddLine(std::string(pkg.name) + ": not installed by this launcher, left alone (uninstall it in Windows "
                                            "Settings > Apps if you no longer need it)");
            continue;
        }
        if (!winget)
        {
            AddLine(std::string(pkg.name) + ": winget is not available; uninstall it in Windows Settings > Apps");
            continue;
        }
        Progress(std::string("Uninstalling ") + pkg.name + "...", pkg.prog, std::string("Uninstalling ") + pkg.name + "...");
        AddLine(std::string("uninstalling ") + pkg.name + " with winget (Windows may ask for permission)...");
        if (Run(std::string("winget uninstall --id ") + pkg.id + " -e --silent --disable-interactivity", "") == 0)
        {
            Unrecord(key);
            ++removed;
        }
    }
#elif defined(__APPLE__)
    AddBrewToPath();
    std::vector<std::string> formulas;
    for (const std::string &r : recorded)
        if (r.rfind("brew:", 0) == 0)
            formulas.push_back(r.substr(5));
    if (!formulas.empty() && HaveCommand("command -v brew"))
    {
        Progress("Uninstalling the Homebrew packages the build installed...", 0.40f, "Running brew uninstall...");
        // a formula already gone makes brew fail the whole command: uninstall the ones still there
        std::string listed;
        Run("brew list --formula -1", "", &listed);
        std::string cmd = "brew uninstall --ignore-dependencies";
        int n = 0;
        for (const std::string &f : formulas)
            if (("\n" + listed).find("\n" + f + "\n") != std::string::npos)
                cmd += " " + f, ++n;
        if (n == 0 || Run(cmd, "") == 0)
        {
            for (const std::string &f : formulas)
                Unrecord("brew:" + f);
            removed += n;
        }
    }
    else
        AddLine("no Homebrew packages were installed by this launcher's builds");
    // the DXVK-Native build cache build_local.sh keeps
    if (const char *home = getenv("HOME"))
        removeDir(std::string(home) + "/Library/Caches/BOZportable");
    if (std::find(recorded.begin(), recorded.end(), "homebrew") != recorded.end())
        AddLine("Homebrew was installed by this launcher: other apps may use it now, so it stays. To remove it, see "
                "https://github.com/Homebrew/install#uninstall-homebrew");
    if (fs::exists("/Library/Developer/CommandLineTools", ec))
        AddLine("Apple's Command Line Tools stay installed (other apps use them; remove with "
                "'sudo rm -rf /Library/Developer/CommandLineTools' if you want)");
#else
    // the SDL3 and DXVK-Native builds tools/linux/build_local.sh keeps
    {
        const char *xdg = getenv("XDG_CACHE_HOME");
        const char *home = getenv("HOME");
        if (xdg && *xdg)
            removeDir(std::string(xdg) + "/BOZportable");
        else if (home)
            removeDir(std::string(home) + "/.cache/BOZportable");
    }
    if (std::find(recorded.begin(), recorded.end(), "apt") != recorded.end())
        AddLine("The build packages installed with apt stay (other programs may use them); remove them with apt if "
                "you want.");
#endif
    SetState(State::Idle, "Removed " + std::to_string(removed) + " item(s). See the log below for details.", 1.0f,
             "Complete");
}

// ---- disk use
uint64_t DirBytes(const fs::path &dir)
{
    std::error_code ec;
    uint64_t total = 0;
    if (!fs::is_directory(dir, ec))
        return 0;
    for (fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; it != end;
         it.increment(ec))
    {
        if (ec)
        {
            ec.clear();
            continue;
        }
        if (it->is_symlink(ec))
        {
            if (it->is_directory(ec))
                it.disable_recursion_pending();
            continue;
        }
        if (it->is_regular_file(ec))
            total += it->file_size(ec);
        ec.clear();
    }
    return total;
}

void ScanTools()
{
    t_quiet = true;
    std::vector<ToolInfo> out;
    const std::vector<std::string> recorded = Recorded();
    auto has = [&](const std::string &k) { return std::find(recorded.begin(), recorded.end(), k) != recorded.end(); };
    auto add = [&](const std::string &name, const fs::path &path, bool ours, bool cache) {
        std::error_code ec;
        if (path.empty() || !fs::exists(path, ec))
            return;
        ToolInfo t;
        t.name = name;
        t.path = path.string();
        t.bytes = DirBytes(path);
        t.ours = ours;
        t.cache = cache;
        if (t.bytes > 0)
            out.push_back(t);
    };
    const std::string src = FindSource();
#if defined(_WIN32)
    const std::string vs = VsInstall(false);
    add("Visual Studio (C++ build tools)", vs, has("winget:Microsoft.VisualStudio.2022.BuildTools"), false);
    {
        const std::string pf86 = EnvVar("ProgramFiles(x86)");
        add("Windows SDK", fs::path(pf86.empty() ? "C:\\Program Files (x86)" : pf86) / "Windows Kits" / "10",
            has("winget:Microsoft.VisualStudio.2022.BuildTools"), false);
    }
    const std::string vcpkg = VcpkgRoot(vs);
    if (!vcpkg.empty())
    {
        const bool ours = has("dir:" + vcpkg) || vcpkg == EnvVar("USERPROFILE") + "\\vcpkg";
        // the tool and its caches apart: the caches can go without breaking anything
        uint64_t caches = 0;
        for (const char *sub : { "buildtrees", "packages", "downloads" })
            caches += DirBytes(fs::path(vcpkg) / sub);
        ToolInfo t;
        t.name = "vcpkg";
        t.path = vcpkg;
        t.bytes = DirBytes(vcpkg) - caches;
        t.ours = ours;
        out.push_back(t);
        if (caches > 0)
        {
            ToolInfo c;
            c.name = "vcpkg work folders (downloads, buildtrees, packages)";
            c.path = vcpkg;
            c.bytes = caches;
            c.ours = ours;
            c.cache = true;
            out.push_back(c);
        }
    }
    if (!EnvVar("LOCALAPPDATA").empty())
    {
        add("vcpkg download cache", fs::path(EnvVar("LOCALAPPDATA")) / "vcpkg" / "downloads", true, true);
        add("vcpkg library cache (rebuilds faster)", fs::path(EnvVar("LOCALAPPDATA")) / "vcpkg" / "archives", true, false);
    }
    {
        std::error_code ec;
        std::string best;
        for (const auto &e : fs::directory_iterator("C:\\VulkanSDK", ec))
            if (e.is_directory(ec) && e.path().string() > best)
                best = e.path().string();
        add("Vulkan SDK", best.empty() ? EnvVar("VULKAN_SDK") : best, has("winget:KhronosGroup.VulkanSDK"), false);
    }
    if (has("winget:Python.Python.3.12") && !EnvVar("LOCALAPPDATA").empty())
        add("Python", fs::path(EnvVar("LOCALAPPDATA")) / "Programs" / "Python" / "Python312", true, false);
    {
        const std::string pf = EnvVar("ProgramFiles");
        add("Git", fs::path(pf.empty() ? "C:\\Program Files" : pf) / "Git", has("winget:Git.Git"), false);
    }
    add("Compiled game objects", fs::path(src) / "build" / "obj", true, true);
#elif defined(__APPLE__)
    add("Apple Command Line Tools", "/Library/Developer/CommandLineTools", has("clt"), false);
    {
        std::string cellar;
        Run("brew --cellar", "", &cellar);
        cellar = Trim(cellar);
        const char *buildFormulas[] = { "dylibbundler", "cmake", "ninja", "meson", "pkg-config", "glslang", "molten-vk",
                                        "vulkan-loader", "vulkan-headers", "sdl3", "ffmpeg", "libvpx" };
        if (!cellar.empty())
        {
            uint64_t used = 0, ours = 0;
            for (const char *f : buildFormulas)
            {
                const uint64_t b = DirBytes(fs::path(cellar) / f);
                used += b;
                if (has(std::string("brew:") + f))
                    ours += b;
            }
            // their dependencies the builds installed
            for (const std::string &r : recorded)
                if (r.rfind("brew:", 0) == 0 &&
                    std::find_if(std::begin(buildFormulas), std::end(buildFormulas),
                                 [&](const char *f) { return r.substr(5) == f; }) == std::end(buildFormulas))
                    ours += DirBytes(fs::path(cellar) / r.substr(5)), used += DirBytes(fs::path(cellar) / r.substr(5));
            if (used > 0)
            {
                ToolInfo t;
                t.name = ours >= used ? "Homebrew packages for the build" : "Homebrew packages for the build (some were there before)";
                t.path = cellar;
                t.bytes = used;
                t.ours = ours > 0;
                out.push_back(t);
            }
        }
    }
    if (const char *home = getenv("HOME"))
        add("DXVK-Native build", fs::path(home) / "Library" / "Caches" / "BOZportable", true, false);
    add("Compiled game objects", fs::path(src) / "build" / "obj", true, true);
#else
    {
        const char *xdg = getenv("XDG_CACHE_HOME");
        const char *home = getenv("HOME");
        const fs::path cache = xdg && *xdg ? fs::path(xdg) / "BOZportable"
                                           : fs::path(home ? home : "/tmp") / ".cache" / "BOZportable";
        add("SDL3 and DXVK-Native builds", cache, true, false);
    }
    add("Compiled game objects", fs::path(src) / "build" / "obj", true, true);
#endif
    add("Source code", fs::path(src) / ".git", true, false);
    std::lock_guard<std::mutex> lk(g_toolsMx);
    g_tools = out;
}

void DoCleanBuildCache()
{
    Progress("Deleting build caches...", 0.2f, "Freeing disk space...");
    std::error_code ec;
    uint64_t freed = 0;
    auto removeDir = [&](const fs::path &dir) {
        if (!fs::exists(dir, ec))
            return;
        const uint64_t b = DirBytes(dir);
        AddLine("removing " + dir.string() + "...");
        fs::remove_all(dir, ec);
        if (ec)
            AddLine("could not remove " + dir.string() + ": " + ec.message());
        else
            freed += b;
        ec.clear();
    };
#if defined(_WIN32)
    const std::string vcpkg = VcpkgRoot(VsInstall(false));
    if (!vcpkg.empty())
        for (const char *sub : { "buildtrees", "packages", "downloads" })
            removeDir(fs::path(vcpkg) / sub);
    if (!EnvVar("LOCALAPPDATA").empty())
        removeDir(fs::path(EnvVar("LOCALAPPDATA")) / "vcpkg" / "downloads");
#endif
    removeDir(fs::path(FindSource()) / "build" / "obj");
#if defined(__APPLE__)
    // Homebrew's downloaded bottles of the build's packages
    Run("brew cleanup --prune=0 dylibbundler cmake ninja meson pkg-config glslang molten-vk vulkan-loader vulkan-headers "
        "sdl3 ffmpeg libvpx",
        "");
#endif
    char mb[32];
    snprintf(mb, sizeof(mb), "%.1f GB", (double)freed / (1024.0 * 1024.0 * 1024.0));
    SetState(State::Idle, std::string("Freed ") + mb + ". The next update rebuilds the game from scratch (it takes longer).",
             1.0f, "Complete");
    ScanTools();
}

void DoPackageLogs()
{
    Progress("Collecting latest log files...", 0.15f, "Collecting logs...");
    std::error_code ec;
    const fs::path desktop = DesktopDir();
    fs::create_directories(desktop, ec);
    const std::string stamp = Timestamp();
    const fs::path stage = fs::temp_directory_path(ec) / ("bozportable_logs_" + stamp);
    fs::remove_all(stage, ec);
    fs::create_directories(stage, ec);

    int count = 0;
    auto copyIfLog = [&](const fs::path &src, const fs::path &rel) {
        if (!fs::is_regular_file(src, ec))
            return;
        const fs::path dst = stage / rel;
        fs::create_directories(dst.parent_path(), ec);
        if (fs::copy_file(src, dst, fs::copy_options::overwrite_existing, ec))
        {
            AddLine("added " + rel.string());
            ++count;
        }
    };

    const fs::path game(g_gameDir);
    const auto scanDir = [&](const fs::path &dir, const fs::path &prefix) {
        for (const auto &e : fs::directory_iterator(dir, fs::directory_options::follow_directory_symlink, ec))
        {
            if (!e.is_regular_file(ec))
                continue;
            const std::string name = LowerStr(e.path().filename().string());
            const std::string ext = LowerStr(e.path().extension().string());
            if (ext == ".log" || ext == ".prev" || ext == ".dmp" || name == "source_commit")
                copyIfLog(e.path(), prefix / e.path().filename());
        }
        ec.clear();
    };

    scanDir(game, ".");
    scanDir(game / "launcher", "launcher");
    scanDir(game / "main", "main");
    const std::string srcDir = FindSource();
    if (!srcDir.empty())
        copyIfLog(fs::path(srcDir) / "build.log", "build.log");

    if (count == 0)
    {
        fs::remove_all(stage, ec);
        SetState(State::Failed, "No log files found to package.");
        return;
    }

    Progress("Creating log archive on Desktop...", 0.65f, "Creating zip archive...");
    const fs::path zipPath = desktop / ("BOZPortable-logs-" + stamp + ".zip");
    fs::remove(zipPath, ec);
#if defined(_WIN32)
    const int rc = Run("powershell -NoProfile -Command \"Compress-Archive -Path '" + stage.string() +
                           "\\*' -DestinationPath '" + zipPath.string() + "' -Force\"",
                       "");
#elif defined(__APPLE__)
    const int rc = Run("ditto -c -k --norsrc " + Quote(stage.string()) + " " + Quote(zipPath.string()), "");
#else
    const int rc = Run("zip -qr " + Quote(zipPath.string()) + " .", stage.string());
#endif
    fs::remove_all(stage, ec);

    if (rc != 0 || !fs::exists(zipPath, ec))
    {
        SetState(State::Failed, "Could not create the log zip on Desktop. See the log below.");
        return;
    }
    SetState(State::Idle, "Packaged " + std::to_string(count) + " log file(s) to " + zipPath.string(), 1.0f, "Complete");
}

void DoExportCleanPortable(std::string version, std::string destParent, bool includeWaw)
{
    Progress("Scanning files for clean portable export...", 0.05f, "Scanning files...");
    std::error_code ec;
    const fs::path srcRoot(g_gameDir);
    if (!fs::exists(srcRoot, ec))
    {
        SetState(State::Failed, "Game folder does not exist.");
        return;
    }

    std::string ver;
    for (char c : version)
    {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_')
            ver += c;
        if (ver.size() >= 12)
            break;
    }
    if (ver.empty())
        ver = "dev";

    const fs::path desktop = destParent.empty() ? fs::path(DesktopDir()) : fs::path(destParent);
    fs::create_directories(desktop, ec);
    fs::path dstRoot = desktop / ("BOZPortable-" + ver);
    if (fs::exists(dstRoot, ec))
        dstRoot = desktop / ("BOZPortable-" + ver + "-" + Timestamp());

    struct CopyItem
    {
        fs::path src;
        fs::path dst;
        uint64_t size = 0;
    };
    std::vector<CopyItem> items;
    uint64_t totalBytes = 0;
    // the waw mod's converted World at War weapons (World at War's own content, from this player's copy)
    const fs::path wawDir = srcRoot / "mods" / "waw";
    int wawFiles = 0;

    auto collectDir = [&](auto &self, const fs::path &curSrc, const fs::path &curDst, bool isMainDir) -> void {
        for (const auto &e : fs::directory_iterator(curSrc, fs::directory_options::follow_directory_symlink, ec))
        {
            const fs::path name = e.path().filename();
            const std::string lower = LowerStr(name.string());
            if (e.is_directory(ec))
            {
                // this PC's own folders: profiles, the shader/pipeline caches (made for this GPU and driver), the
                // second test client's home, and the scripts dumped for debugging
                if (curSrc == srcRoot && (lower == "launcher" || lower == "players" || lower == "source" || lower == "obj" ||
                                          lower == "cache" || lower == "client2"))
                    continue;
                // (vkcache: the native Vulkan renderer's shaders and pipeline cache, made for this GPU and driver)
                if (isMainDir && (lower == "screenshots" || lower == "launcher" || lower == "players" || lower == "bo1_raw" ||
                                  lower == "vkcache"))
                    continue;
                if (curSrc == wawDir && (lower == "zone" || lower == "images" || lower == "sound") && !includeWaw)
                    continue;
                self(self, e.path(), curDst / name, curSrc == srcRoot && lower == "main");
            }
            else if (e.is_regular_file(ec))
            {
                if (IsExcludedCleanFile(e.path()))
                    continue;
                // the game archives are written trimmed and with Opus sounds after the copy (WriteCompactArchives)
                if (isMainDir && LowerStr(e.path().extension().string()) == ".iwd")
                    continue;
                const uint64_t sz = e.file_size(ec);
                totalBytes += sz;
                {
                    const std::string rel = e.path().lexically_relative(wawDir).generic_string();
                    wawFiles += !rel.empty() && rel.rfind("..", 0) != 0 &&
                                (rel.rfind("zone/", 0) == 0 || rel.rfind("images/", 0) == 0 || rel.rfind("sound/", 0) == 0);
                }
                items.push_back({ e.path(), curDst / name, sz });
            }
        }
        ec.clear();
    };
    collectDir(collectDir, srcRoot, dstRoot, false);

    if (items.empty())
    {
        SetState(State::Failed, "No files found to export.");
        return;
    }

    AddLine("exporting " + std::to_string(items.size()) + " file(s) to " + dstRoot.string());
    AddLine(includeWaw ? "World at War weapons: " + std::to_string(wawFiles) + " converted file(s) included"
                       : std::string("World at War weapons: left out"));
    uint64_t doneBytes = 0;
    for (size_t i = 0; i < items.size(); ++i)
    {
        const CopyItem &it = items[i];
        fs::create_directories(it.dst.parent_path(), ec);
        if (!fs::copy_file(it.src, it.dst, fs::copy_options::overwrite_existing, ec))
        {
            AddLine("failed to copy " + it.src.string() + ": " + ec.message());
            SetState(State::Failed, "Portable export failed while copying files. See the log below.");
            return;
        }
#if !defined(_WIN32)
        if (it.dst.parent_path() == dstRoot &&
            (it.dst.filename() == "BO1Zombies" || it.dst.filename() == "Play.command" ||
             it.dst.filename() == "Play.sh"))
            fs::permissions(it.dst, fs::perms::owner_all | fs::perms::group_read | fs::perms::group_exec |
                                        fs::perms::others_read | fs::perms::others_exec,
                            ec);
#endif
        doneBytes += it.size;
        const float frac = totalBytes > 0 ? 0.05f + 0.45f * static_cast<float>(static_cast<double>(doneBytes) /
                                                                               static_cast<double>(totalBytes))
                                          : static_cast<float>(i + 1) / static_cast<float>(items.size());
        Progress("Exporting clean portable build (" + std::to_string(i + 1) + "/" + std::to_string(items.size()) + ")...",
                 frac, "Copying " + it.dst.filename().string());
    }

    // the game archives: only what Zombies uses, the sounds as Opus (the game folder's own archives as they are)
    {
        std::string err;
        const bool ok = bo1import::WriteCompactArchives(
            g_gameDir, dstRoot.string(),
            [&](const std::string &label, uint64_t done, uint64_t total) {
                Progress("Writing the game archives (trimmed, Opus sounds)...",
                         total ? 0.5f + 0.5f * (float)((double)done / (double)total) : 0.5f, label);
            },
            err);
        if (!ok)
        {
            AddLine("game archives: " + err);
            SetState(State::Failed, "Portable export failed while writing the game archives: " + err);
            return;
        }
    }

    SetState(State::Idle,
             "Exported clean portable build to " + dstRoot.string() +
                 (includeWaw && wawFiles ? " (with your converted World at War weapons: keep it to your own devices)" : ""),
             1.0f, "Complete");
}
} // namespace

void UninstallBuildTools()
{
    Launch([] {
        DoUninstallBuildTools();
        ScanTools();
    });
}

void ScanBuildTools()
{
    if (g_toolsScanning)
        return;
    if (g_toolsThread.joinable())
        g_toolsThread.join();
    g_toolsScanning = true;
    g_toolsThread = std::thread([] {
        ScanTools();
        g_toolsScanning = false;
    });
}

bool ScanningBuildTools()
{
    return g_toolsScanning;
}

std::vector<ToolInfo> BuildTools()
{
    std::lock_guard<std::mutex> lk(g_toolsMx);
    return g_tools;
}

void CleanBuildCache()
{
    Launch(DoCleanBuildCache);
}

void ExportCleanPortable(const std::string &version, const std::string &destParent, bool includeWaw)
{
    static std::string s_ver, s_dest;
    static bool s_waw;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        if (g_status.state == State::Checking || g_status.state == State::Working)
            return;
        s_ver = version;
        s_dest = destParent;
        s_waw = includeWaw;
    }
    Launch([] { DoExportCleanPortable(s_ver, s_dest, s_waw); });
}

void PackageLatestLogs()
{
    Launch(DoPackageLogs);
}

bool Busy()
{
    std::lock_guard<std::mutex> lk(g_mx);
    return g_status.state == State::Checking || g_status.state == State::Working;
}

Status Get()
{
    std::lock_guard<std::mutex> lk(g_mx);
    return g_status;
}

void Restart()
{
#if defined(_WIN32)
    std::string cmd = "\"" + g_exePath + "\"";
    STARTUPINFOA si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (CreateProcessA(g_exePath.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, g_gameDir.c_str(), &si, &pi))
    {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
#else
    char *argv[] = { (char *)g_exePath.c_str(), nullptr };
    pid_t pid = 0;
    posix_spawn(&pid, g_exePath.c_str(), nullptr, nullptr, argv, environ);
#endif
}
} // namespace bo1l::update
