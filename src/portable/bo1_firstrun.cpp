// BOZportable first-run setup (replaces the launcher's "Assets & Setup" tab).
//
// Before the engine starts, check that the game folder holds the retail Black Ops files the Zombies port needs. If
// not, find a retail install (Steam on Windows, or ask with a folder picker), then copy (or hard-link, when on the same
// drive) the Zombies files into the game folder with a small progress window. Uses SDL3 only, so the same code runs
// on Windows and macOS. Mirrors pack_zombies.py / zombies_manifest.json.
//
// The .iwd archives are not linked or copied whole: they are written again with only the images and sounds the
// Zombies fastfiles use (bo1_iwdtrim.cpp), ~3 GB of the retail ~7 GB.
#include "bo1_installs.h"
#include "bo1_iwdtrim.h"
#include "bo1_opus.h"

#include <SDL3/SDL.h>
#include <algorithm>
#include <cctype>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace
{
const char *const kCoreFastfiles[] = {
    "code_pre_gfx", "code_pre_gfx_mp", "code_post_gfx", "code_post_gfx_mp", "common", "common_mp", "common_patch",
    "common_zombie", "common_zombie_patch", "frontend", "frontend_patch", "patch", "patch_mp", "patch_ui",
    "patch_ui_mp", "ui", "ui_mp", "ui_viewer_mp",
};
const char *const kMaps[] = {
    "zombie_theater", "zombie_pentagon", "zombietron", "zombie_cosmodrome", "zombie_coast", "zombie_temple",
    "zombie_moon", "zombie_cod5_prototype", "zombie_cod5_asylum", "zombie_cod5_sumpf", "zombie_cod5_factory",
};
struct LangPrefix
{
    const char *lang;
    const char *prefix;
};
const LangPrefix kLangs[] = { { "english", "en" }, { "french", "fr" }, { "german", "ge" }, { "italian", "it" },
                              { "spanish", "sp" }, { "russian", "ru" }, { "polish", "po" }, { "japanese", "ja" } };
const char *const kCoreVideos[] = { "default.bik", "frontend.bik", "treyarch.bik" };

std::string Lower(std::string s)
{
    for (char &c : s)
        c = (char)tolower((unsigned char)c);
    return s;
}

// case-insensitive child lookup (retail folders are "zone/Common", "main", ...)
fs::path Child(const fs::path &dir, const char *name)
{
    std::error_code ec;
    for (const auto &e : fs::directory_iterator(dir, ec))
        if (Lower(e.path().filename().string()) == Lower(name))
            return e.path();
    return {};
}

bool HasCoreFiles(const fs::path &dir)
{
    const fs::path zone = Child(dir, "zone");
    if (zone.empty())
        return false;
    const fs::path common = Child(zone, "common");
    return !common.empty() && !Child(common, "code_post_gfx.ff").empty() && !Child(dir, "main").empty();
}

struct Job
{
    fs::path src;
    fs::path rel;
    uintmax_t size;
};

std::vector<Job> PlanImport(const fs::path &retail)
{
    std::vector<Job> jobs;
    std::error_code ec;
    std::string lang = "english";
    if (fs::path loc = Child(retail, "localization.txt"); !loc.empty())
    {
        std::ifstream in(loc);
        std::string line;
        if (std::getline(in, line))
        {
            while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
                line.pop_back();
            if (!line.empty())
                lang = Lower(line);
        }
        jobs.push_back({ loc, "localization.txt", fs::file_size(loc, ec) });
    }
    std::string prefix = "en";
    for (const LangPrefix &l : kLangs)
        if (lang == l.lang)
            prefix = l.prefix;
    std::vector<std::string> stems;
    for (const char *ff : kCoreFastfiles)
        stems.push_back(ff);
    for (const char *map : kMaps)
    {
        stems.push_back(map);
        stems.push_back(std::string(map) + "_patch");
    }
    auto allowed = [&](const std::string &stem) {
        const std::string s = Lower(stem);
        for (const std::string &base : stems)
            if (s == base || s == prefix + "_" + base || s == "localized_" + base)
                return true;
        return false;
    };
    if (fs::path zone = Child(retail, "zone"); !zone.empty())
        for (const auto &sub : fs::directory_iterator(zone, ec))
        {
            const std::string subName = Lower(sub.path().filename().string());
            if (!sub.is_directory(ec) || (subName != "common" && subName != lang))
                continue;
            for (const auto &ff : fs::directory_iterator(sub.path(), ec))
                if (ff.is_regular_file(ec) && Lower(ff.path().extension().string()) == ".ff" && allowed(ff.path().stem().string()))
                    jobs.push_back({ ff.path(), fs::path("zone") / sub.path().filename() / ff.path().filename(), ff.file_size(ec) });
        }
    if (fs::path main = Child(retail, "main"); !main.empty())
    {
        for (const auto &f : fs::directory_iterator(main, ec))
        {
            const std::string name = Lower(f.path().filename().string());
            if (!f.is_regular_file(ec) || f.path().extension() != ".iwd")
                continue;
            if (name.rfind("localized_", 0) == 0 && name.rfind("localized_" + lang + "_", 0) != 0)
                continue;
            jobs.push_back({ f.path(), fs::path("main") / f.path().filename(), f.file_size(ec) });
        }
        if (fs::path video = Child(main, "video"); !video.empty())
            for (const auto &f : fs::directory_iterator(video, ec))
            {
                const std::string name = Lower(f.path().filename().string());
                if (!f.is_regular_file(ec) || f.path().extension() != ".bik")
                    continue;
                bool want = false;
                for (const char *v : kCoreVideos)
                    want |= name == v;
                for (const char *map : kMaps)
                    want |= name.rfind(map, 0) == 0;
                if (want)
                    jobs.push_back({ f.path(), fs::path("main") / "video" / f.path().filename(), f.file_size(ec) });
            }
    }
    return jobs;
}

#ifndef _WIN32
// the drive_c folders of the Wine bottles / prefixes on this Mac (or Linux machine)
std::vector<fs::path> WineDrives(const fs::path &home)
{
    std::vector<fs::path> drives;
    std::error_code ec;
    auto addBottles = [&](const fs::path &bottles) {
        for (const auto &e : fs::directory_iterator(bottles, ec))
            if (fs::is_directory(e.path() / "drive_c", ec))
                drives.push_back(e.path() / "drive_c");
        ec.clear();
    };
    addBottles(home / "Library/Application Support/CrossOver/Bottles");
    addBottles(home / "Library/Containers/com.isaacmarovitz.Whisky/Bottles");
    addBottles(home / "Library/Application Support/com.isaacmarovitz.Whisky/Bottles");
    // wrapper apps (Wineskin, Kegworks, Porting Kit): <name>.app/Contents/SharedSupport/prefix/drive_c
    for (const fs::path &apps : { home / "Applications/Wineskin", home / "Applications/Kegworks", home / "Applications",
                                  fs::path("/Applications"), home / "Applications/Porting Kit" })
    {
        for (const auto &e : fs::directory_iterator(apps, ec))
        {
            const fs::path prefix = e.path() / "Contents/SharedSupport/prefix/drive_c";
            if (e.path().extension() == ".app" && fs::is_directory(prefix, ec))
                drives.push_back(prefix);
        }
        ec.clear();
    }
    for (const fs::path &prefix : { home / ".wine", home / "Games/wine", home / ".local/share/wineprefixes" })
    {
        if (fs::is_directory(prefix / "drive_c", ec))
            drives.push_back(prefix / "drive_c");
        else
            addBottles(prefix);
        ec.clear();
    }
    return drives;
}

// the places a Windows install of the game can be inside one drive_c: Steam (with its other library folders, Windows
// paths mapped through the prefix's dosdevices) and the disc / Activision install folders
void AddWindowsRoots(const fs::path &driveC, std::vector<fs::path> &roots)
{
    std::error_code ec;
    for (const char *rel : { "Program Files (x86)/Steam", "Program Files/Steam" })
    {
        const fs::path steam = driveC / rel;
        if (!fs::is_directory(steam, ec))
            continue;
        roots.push_back(steam / "steamapps" / "common");
        std::ifstream vdf(steam / "steamapps" / "libraryfolders.vdf");
        std::string line;
        while (std::getline(vdf, line))
        {
            const size_t key = line.find("\"path\"");
            if (key == std::string::npos)
                continue;
            const size_t a = line.find('"', key + 6);
            const size_t b = a == std::string::npos ? a : line.find('"', a + 1);
            if (b == std::string::npos || b < a + 3)
                continue;
            // "D:\\Games\\SteamLibrary" -> <prefix>/dosdevices/d:/Games/SteamLibrary
            std::string path = line.substr(a + 1, b - a - 1), rest;
            for (size_t i = 2; i < path.size(); ++i)
                if (!(path[i] == '\\' && i + 1 < path.size() && path[i + 1] == '\\'))
                    rest += path[i] == '\\' ? '/' : path[i];
            std::string drive(1, (char)tolower((unsigned char)path[0]));
            const fs::path mapped = driveC.parent_path() / "dosdevices" / (drive + ":") / fs::path(rest).relative_path();
            roots.push_back(mapped / "steamapps" / "common");
        }
    }
    for (const char *rel : { "Program Files (x86)/Activision", "Program Files/Activision", "Program Files (x86)",
                             "Program Files", "Games" })
        roots.push_back(driveC / rel);
}
#endif

// the folders games install into: Steam's libraries (steamapps/common), Wine bottles on a Mac, the usual install folders
std::vector<fs::path> InstallRoots()
{
    std::vector<fs::path> roots;
#ifdef _WIN32
    char steam[MAX_PATH] = {};
    DWORD size = sizeof(steam);
    if (RegGetValueA(HKEY_CURRENT_USER, "Software\\Valve\\Steam", "SteamPath", RRF_RT_REG_SZ, nullptr, steam, &size) == ERROR_SUCCESS)
    {
        roots.push_back(fs::path(steam) / "steamapps" / "common");
        std::ifstream vdf(fs::path(steam) / "steamapps" / "libraryfolders.vdf");
        std::string line;
        while (std::getline(vdf, line))
        {
            const size_t key = line.find("\"path\"");
            if (key == std::string::npos)
                continue;
            const size_t a = line.find('"', key + 6);
            const size_t b = a == std::string::npos ? a : line.find('"', a + 1);
            if (b == std::string::npos)
                continue;
            std::string path = line.substr(a + 1, b - a - 1);
            std::string unescaped;
            for (size_t i = 0; i < path.size(); ++i)
                if (!(path[i] == '\\' && i + 1 < path.size() && path[i + 1] == '\\'))
                    unescaped += path[i];
            roots.push_back(fs::path(unescaped) / "steamapps" / "common");
        }
    }
    roots.push_back("C:/Program Files (x86)/Steam/steamapps/common");
#else
    if (const char *home = getenv("HOME"))
    {
        roots.push_back(fs::path(home) / "Library/Application Support/Steam/steamapps/common");
        roots.push_back(fs::path(home) / ".steam/steam/steamapps/common");
        roots.push_back(fs::path(home) / ".local/share/Steam/steamapps/common");
#if defined(__linux__) && !defined(__ANDROID__)
        // native Steam's other library folders (SteamOS: a microSD card under /run/media/...), where Steam for Linux
        // (on a Steam Deck or Steam Frame too) installs the Windows game for Proton
        for (const char *steamDir : { ".local/share/Steam", ".steam/steam" })
        {
            std::ifstream vdf(fs::path(home) / steamDir / "steamapps" / "libraryfolders.vdf");
            std::string line;
            while (std::getline(vdf, line))
            {
                const size_t key = line.find("\"path\"");
                if (key == std::string::npos)
                    continue;
                const size_t a = line.find('"', key + 6);
                const size_t b = a == std::string::npos ? a : line.find('"', a + 1);
                if (b != std::string::npos)
                    roots.push_back(fs::path(line.substr(a + 1, b - a - 1)) / "steamapps" / "common");
            }
        }
#endif
        // Black Ops is a Windows game: on a Mac it is usually installed in a Wine bottle (CrossOver, Whisky, Wineskin /
        // Kegworks wrappers, Porting Kit, a plain Wine prefix), with Steam for Windows or from the disc
        for (const fs::path &driveC : WineDrives(fs::path(home)))
            AddWindowsRoots(driveC, roots);
    }
#endif
    return roots;
}

std::vector<fs::path> CandidateInstalls()
{
    const std::vector<fs::path> roots = InstallRoots();
    std::vector<fs::path> found;
    std::error_code ec;
    for (const fs::path &root : roots)
        for (const char *name : { "Call of Duty Black Ops", "Call of Duty: Black Ops", "Call of Duty - Black Ops" })
        {
            const fs::path dir = root / name;
            // the same folder reached twice (Steam's own path and the default one, in other case or with other
            // slashes) is listed once
            if (fs::is_directory(dir, ec) && HasCoreFiles(dir)
                && std::none_of(found.begin(), found.end(), [&](const fs::path &f) {
                       std::error_code eq;
                       return fs::equivalent(f, dir, eq);
                   }))
                found.push_back(dir.lexically_normal().make_preferred());
        }
    return found;
}

std::atomic<int> s_dialogDone;
std::string s_dialogPath;

void SDLCALL FolderPicked(void *, const char *const *filelist, int)
{
    if (filelist && filelist[0])
        s_dialogPath = filelist[0];
    s_dialogDone = 1;
}

std::string PickFolder()
{
    s_dialogDone = 0;
    s_dialogPath.clear();
    SDL_ShowOpenFolderDialog(FolderPicked, nullptr, nullptr, nullptr, false);
    while (!s_dialogDone)
    {
        SDL_PumpEvents();
        SDL_Delay(15);
    }
    return s_dialogPath;
}

int Ask(const char *title, const char *text, const char *const *buttons, int count)
{
    std::vector<SDL_MessageBoxButtonData> data;
    for (int i = 0; i < count; ++i)
        data.push_back({ i == 0 ? (Uint32)SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT : 0u, i, buttons[i] });
    SDL_MessageBoxData box = {};
    box.flags = SDL_MESSAGEBOX_INFORMATION;
    box.title = title;
    box.message = text;
    box.numbuttons = count;
    box.buttons = data.data();
    int pressed = -1;
    if (!SDL_ShowMessageBox(&box, &pressed))
        return -1;
    return pressed;
}

// A game folder copied to another PC keeps its main / zone links (the build folder links them to the source
// checkout's): pointing nowhere, they block the import from creating real folders. Drop a dangling link.
void DropDanglingLinks(const fs::path &dest)
{
    for (const char *name : { "main", "zone" })
    {
        std::error_code ec;
        const fs::path p = dest / name;
        if (fs::exists(fs::symlink_status(p, ec)) && !fs::exists(p, ec))
            fs::remove(p, ec);
    }
}

using Report = std::function<void(const std::string &current, uint64_t done, uint64_t total, int files, int totalFiles)>;

bool IsIwd(const fs::path &p)
{
    return Lower(p.extension().string()) == ".iwd";
}

// Trims the archives `iwds` (source -> target pairs) by what the fastfiles `ffs` use. Archives with nothing left are
// removed from the target. *done advances by the fastfile and archive sizes.
bool TrimArchives(const std::vector<std::pair<fs::path, fs::path>> &iwds, const std::vector<fs::path> &ffs,
                  uint64_t &done, uint64_t total, int &files, int totalFiles, const Report &report, std::string &err)
{
    bo1trim::Trimmer trimmer;
    for (const auto &w : iwds)
        if (!trimmer.AddArchive(w.first, err))
            return false;
    std::error_code ec;
    for (const fs::path &ff : ffs)
    {
        const uint64_t base = done;
        const std::string label = "Checking what the maps use: " + ff.filename().string();
        report(label, done, total, files, totalFiles);
        if (!trimmer.ScanFastfile(ff, [&](uint64_t read) { report(label, base + read, total, files, totalFiles); }, err))
            return false;
        done = base + fs::file_size(ff, ec);
        report(label, done, total, ++files, totalFiles);
    }
    uint64_t kept = 0;
    for (const auto &w : iwds)
    {
        report("Writing " + w.second.filename().string(), done, total, files, totalFiles);
        const uint64_t size = fs::file_size(w.first, ec);
        int entries = 0;
        uint64_t bytes = 0;
        fs::create_directories(w.second.parent_path(), ec);
        if (!trimmer.Write(w.first, w.second, entries, bytes, err))
            return false;
        if (entries == 0)
            fs::remove(w.second, ec); // nothing the maps use (an earlier full import's copy goes too)
        kept += bytes;
        done += size;
        report(w.second.filename().string(), done, total, ++files, totalFiles);
    }
    SDL_Log("import: game archives trimmed to %.2f GB", kept / 1073741824.0);
    // the launcher's "done" mark for Trim Game Files (IsTrimmed)
    if (!iwds.empty())
        std::ofstream(iwds.front().second.parent_path() / "bo1_trimmed.txt") << "trimmed to " << kept << " bytes\n";
    return true;
}

// Links (same drive) or copies the files, trimming the archives. linked counts the hard links made.
bool ImportJobs(const std::vector<Job> &jobs, const fs::path &dest, const Report &report, std::string &err, int &linked)
{
    DropDanglingLinks(dest);
    uint64_t total = 0, done = 0;
    for (const Job &j : jobs)
        total += j.size;
    std::vector<std::pair<fs::path, fs::path>> iwds;
    std::vector<fs::path> ffs;
    for (const Job &j : jobs)
    {
        if (IsIwd(j.src))
            iwds.emplace_back(j.src, dest / j.rel);
        else if (Lower(j.src.extension().string()) == ".ff" && bo1trim::ScanThisFastfile(j.src.stem().string()))
        {
            ffs.push_back(j.src);
            total += j.size; // read a second time, for the trim
        }
    }
    const int totalFiles = (int)(jobs.size() + ffs.size());
    int files = 0;
    std::error_code ec;
    for (const Job &j : jobs)
    {
        if (IsIwd(j.src))
            continue;
        report(j.rel.string(), done, total, files, totalFiles);
        const fs::path target = dest / j.rel;
        fs::create_directories(target.parent_path(), ec);
        std::error_code e2;
        // already there with the same size (a re-import): keep it
        if (!(fs::exists(target, e2) && fs::file_size(target, e2) == j.size && !e2))
        {
            fs::remove(target, ec);
            ec.clear();
            fs::create_hard_link(j.src, target, ec); // same drive: instant, no extra space
            if (!ec)
                ++linked;
            else
            {
                ec.clear();
                fs::copy_file(j.src, target, fs::copy_options::overwrite_existing, ec);
                if (ec)
                {
                    err = j.rel.string() + ": " + ec.message();
                    return false;
                }
            }
        }
        done += j.size;
        report(j.rel.string(), done, total, ++files, totalFiles);
    }
    if (!TrimArchives(iwds, ffs, done, total, files, totalFiles, report, err))
        return false;
    if (!HasCoreFiles(dest))
    {
        err = "The import finished but the core files are still missing.";
        return false;
    }
    return true;
}

bool RunImport(const fs::path &retail, const fs::path &dest)
{
    const std::vector<Job> jobs = PlanImport(retail);
    SDL_Window *window = SDL_CreateWindow("BO1 Zombies - importing game files", 640, 160, 0);
    SDL_Renderer *renderer = window ? SDL_CreateRenderer(window, nullptr) : nullptr;
    uint64_t lastDraw = 0;
    const Report report = [&](const std::string &current, uint64_t done, uint64_t total, int files, int totalFiles) {
        const uint64_t now = SDL_GetTicks();
        if (now - lastDraw < 33 && files < totalFiles)
            return;
        lastDraw = now;
        SDL_Event ev;
        while (SDL_PollEvent(&ev))
        {
        }
        if (!renderer)
            return;
        SDL_SetRenderDrawColor(renderer, 14, 12, 12, 255);
        SDL_RenderClear(renderer);
        SDL_SetRenderDrawColor(renderer, 220, 210, 190, 255);
        SDL_RenderDebugText(renderer, 20, 24, "Importing Black Ops Zombies files from your install...");
        SDL_RenderDebugText(renderer, 20, 44, current.c_str());
        SDL_FRect bg = { 20, 80, 600, 24 };
        SDL_SetRenderDrawColor(renderer, 60, 20, 18, 255);
        SDL_RenderFillRect(renderer, &bg);
        SDL_FRect bar = { 20, 80, total ? 600.0f * (float)((double)done / (double)total) : 600.0f, 24 };
        SDL_SetRenderDrawColor(renderer, 170, 30, 22, 255);
        SDL_RenderFillRect(renderer, &bar);
        char line[96];
        snprintf(line, sizeof(line), "%d / %d files  (%.1f / %.1f GB)", files, totalFiles, done / 1073741824.0,
                 total / 1073741824.0);
        SDL_SetRenderDrawColor(renderer, 220, 210, 190, 255);
        SDL_RenderDebugText(renderer, 20, 120, line);
        SDL_RenderPresent(renderer);
    };
    std::string err;
    int linked = 0;
    const bool ok = !jobs.empty() && ImportJobs(jobs, dest, report, err, linked);
    if (!ok)
        SDL_Log("import: %s", err.c_str());
    if (renderer)
        SDL_DestroyRenderer(renderer);
    if (window)
        SDL_DestroyWindow(window);
    return ok;
}
} // namespace

// Returns false when the player quit setup (the game should exit).
bool BO1_FirstRunSetup(const char *gameDir)
{
    const fs::path dest = gameDir && *gameDir ? fs::path(gameDir) : fs::current_path();
    if (HasCoreFiles(dest))
        return true;
    const bool hadVideo = SDL_WasInit(SDL_INIT_VIDEO) != 0;
    if (!hadVideo && !SDL_InitSubSystem(SDL_INIT_VIDEO))
        return true; // no UI possible: let the engine report the missing files
    bool result = false;
    std::vector<fs::path> found = CandidateInstalls();
    for (;;)
    {
        std::string text = "Black Ops Zombies needs the files from your copy of Call of Duty: Black Ops.\n\n";
        int choice;
        if (!found.empty())
        {
            text += "Found an install at:\n" + found[0].string() + "\n\nImport the Zombies files from it?";
            const char *buttons[] = { "Import", "Choose Folder...", "Quit" };
            choice = Ask("BO1 Zombies setup", text.c_str(), buttons, 3);
        }
        else
        {
            text += "Choose your Black Ops folder (the one with the \"main\" and \"zone\" folders).";
            const char *buttons[] = { "Choose Folder...", "Quit" };
            choice = Ask("BO1 Zombies setup", text.c_str(), buttons, 2);
            choice = choice == 0 ? 1 : 2;
        }
        if (choice == 2 || choice < 0)
            break;
        fs::path source;
        if (choice == 0)
            source = found[0];
        else
        {
            const std::string picked = PickFolder();
            if (picked.empty())
                continue;
            source = picked;
            if (!HasCoreFiles(source))
            {
                const char *ok[] = { "OK" };
                Ask("BO1 Zombies setup", "That folder doesn't contain the Black Ops \"zone\" and \"main\" folders.", ok, 1);
                continue;
            }
        }
        if (RunImport(source, dest))
        {
            result = true;
            break;
        }
        const char *ok[] = { "Try Again", "Quit" };
        if (Ask("BO1 Zombies setup", "Some files could not be imported (see the log). Check free space and try again.", ok, 2) != 0)
            break;
    }
    if (!hadVideo)
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
    return result;
}

// ---------------------------------------------------------------------------------------------------------------------
// The launcher's "Game Files" screen: the same checks and import, run in the background with progress.
#include "bo1_import.h"
#include <mutex>
#include <thread>

namespace bo1import
{
bool HasCoreFiles(const std::string &dir)
{
    return ::HasCoreFiles(fs::path(dir));
}

std::vector<std::string> FindInstalls()
{
    SDL_Log("import: looking for Black Ops installs");
    std::vector<std::string> out;
    for (const fs::path &p : CandidateInstalls())
        out.push_back(p.string());
    return out;
}

bool IsRetailFolder(const std::string &dir)
{
    return ::HasCoreFiles(fs::path(dir));
}

static std::mutex s_mx;
static std::thread s_worker;
static Status s_status;

static Report Reporter()
{
    return [](const std::string &current, uint64_t done, uint64_t total, int files, int totalFiles) {
        std::lock_guard<std::mutex> lk(s_mx);
        s_status.current = current;
        s_status.doneBytes = done;
        s_status.totalBytes = total;
        s_status.files = files;
        s_status.totalFiles = totalFiles;
    };
}

Status Get()
{
    std::lock_guard<std::mutex> lk(s_mx);
    return s_status;
}

bool Busy()
{
    std::lock_guard<std::mutex> lk(s_mx);
    return s_status.running;
}

void Start(const std::string &source, const std::string &dest)
{
    if (Busy())
        return;
    if (s_worker.joinable())
        s_worker.join();
    {
        std::lock_guard<std::mutex> lk(s_mx);
        s_status = Status();
        s_status.running = true;
        s_status.source = source;
    }
    s_worker = std::thread([source, dest] {
        const std::vector<Job> jobs = PlanImport(fs::path(source));
        std::string err = jobs.empty() ? "No Black Ops files found in that folder." : "";
        int linked = 0;
        const bool ok = !jobs.empty() && ImportJobs(jobs, fs::path(dest), Reporter(), err, linked);
        std::lock_guard<std::mutex> lk(s_mx);
        s_status.running = false;
        s_status.finished = true;
        s_status.ok = ok;
        s_status.error = err;
        s_status.linked = linked;
    });
}

void StartTrim(const std::string &dest)
{
    if (Busy())
        return;
    if (s_worker.joinable())
        s_worker.join();
    {
        std::lock_guard<std::mutex> lk(s_mx);
        s_status = Status();
        s_status.running = true;
        s_status.trimming = true;
        s_status.source = dest;
    }
    s_worker = std::thread([dest] {
        // the game folder's own files, trimmed in place
        std::error_code ec;
        std::vector<std::pair<fs::path, fs::path>> iwds;
        std::vector<fs::path> ffs;
        uint64_t total = 0, done = 0;
        if (const fs::path main = Child(fs::path(dest), "main"); !main.empty())
            for (const auto &f : fs::directory_iterator(main, ec))
                if (f.is_regular_file(ec) && IsIwd(f.path()))
                {
                    iwds.emplace_back(f.path(), f.path());
                    total += f.file_size(ec);
                }
        if (const fs::path zone = Child(fs::path(dest), "zone"); !zone.empty())
            for (const auto &sub : fs::directory_iterator(zone, ec))
                for (const auto &ff : fs::directory_iterator(sub.path(), ec))
                    if (ff.is_regular_file(ec) && Lower(ff.path().extension().string()) == ".ff" &&
                        bo1trim::ScanThisFastfile(ff.path().stem().string()))
                    {
                        ffs.push_back(ff.path());
                        total += ff.file_size(ec);
                    }
        std::sort(iwds.begin(), iwds.end());
        std::sort(ffs.begin(), ffs.end());
        int files = 0;
        std::string err;
        bool ok = !iwds.empty() && !ffs.empty();
        if (!ok)
            err = "No game files to trim.";
        else
            ok = TrimArchives(iwds, ffs, done, total, files, (int)(iwds.size() + ffs.size()), Reporter(), err);
        std::lock_guard<std::mutex> lk(s_mx);
        s_status.running = false;
        s_status.finished = true;
        s_status.ok = ok;
        s_status.error = err;
    });
}

// the folder's archives and the fastfiles that decide what a trim keeps
static void GameArchives(const fs::path &dir, std::vector<fs::path> &iwds, std::vector<fs::path> &ffs, uint64_t &bytes)
{
    std::error_code ec;
    if (const fs::path main = Child(dir, "main"); !main.empty())
        for (const auto &f : fs::directory_iterator(main, ec))
            if (f.is_regular_file(ec) && IsIwd(f.path()))
            {
                iwds.push_back(f.path());
                bytes += f.file_size(ec);
            }
    if (const fs::path zone = Child(dir, "zone"); !zone.empty())
        for (const auto &sub : fs::directory_iterator(zone, ec))
            for (const auto &ff : fs::directory_iterator(sub.path(), ec))
                if (ff.is_regular_file(ec) && Lower(ff.path().extension().string()) == ".ff" &&
                    bo1trim::ScanThisFastfile(ff.path().stem().string()))
                    ffs.push_back(ff.path());
    std::sort(iwds.begin(), iwds.end());
    std::sort(ffs.begin(), ffs.end());
}

static bool CompressAll(const std::vector<fs::path> &iwds, const Report &report, std::string &err, uint64_t &in,
                        uint64_t &out)
{
    std::error_code ec;
    uint64_t total = 0, base = 0;
    for (const fs::path &p : iwds)
        total += fs::file_size(p, ec);
    int files = 0;
    for (const fs::path &p : iwds)
    {
        const uint64_t size = fs::file_size(p, ec);
        if (bo1opus::ArchiveHasAdpcm(p))
        {
            const std::string label = "Compressing the sounds: " + p.filename().string();
            bo1opus::Stats st;
            if (!bo1opus::CompressArchive(p, p, [&](uint64_t d, uint64_t) { report(label, base + d, total, files, (int)iwds.size()); },
                                          st, err))
                return false;
            in += st.bytesIn;
            out += st.bytesOut;
            SDL_Log("opus: %s: %d sounds, %.1f -> %.1f MB", p.filename().string().c_str(), st.converted,
                    st.bytesIn / 1048576.0, st.bytesOut / 1048576.0);
        }
        base += size;
        report(p.filename().string(), base, total, ++files, (int)iwds.size());
    }
    return true;
}

void StartCompress(const std::string &dest)
{
    if (Busy())
        return;
    if (s_worker.joinable())
        s_worker.join();
    {
        std::lock_guard<std::mutex> lk(s_mx);
        s_status = Status();
        s_status.running = true;
        s_status.compressing = true;
        s_status.source = dest;
    }
    s_worker = std::thread([dest] {
        std::vector<fs::path> iwds, ffs;
        uint64_t bytes = 0, in = 0, out = 0;
        GameArchives(fs::path(dest), iwds, ffs, bytes);
        std::string err;
        bool ok = !iwds.empty();
        if (!ok)
            err = "No game archives to compress.";
        else
            ok = CompressAll(iwds, Reporter(), err, in, out);
        std::lock_guard<std::mutex> lk(s_mx);
        s_status.running = false;
        s_status.finished = true;
        s_status.ok = ok;
        s_status.error = err;
        s_status.soundBytesIn = in;
        s_status.soundBytesOut = out;
    });
}

bool NeedsCompress(const std::string &dir)
{
    std::vector<fs::path> iwds, ffs;
    uint64_t bytes = 0;
    GameArchives(fs::path(dir), iwds, ffs, bytes);
    for (const fs::path &p : iwds)
        if (bo1opus::ArchiveHasAdpcm(p))
            return true;
    return false;
}

bool WriteCompactArchives(const std::string &srcGameDir, const std::string &dstGameDir,
                          const std::function<void(const std::string &, uint64_t, uint64_t)> &report, std::string &err)
{
    std::vector<fs::path> iwds, ffs;
    uint64_t bytes = 0;
    GameArchives(fs::path(srcGameDir), iwds, ffs, bytes);
    if (iwds.empty())
        return true;
    std::error_code ec;
    uint64_t ffBytes = 0;
    for (const fs::path &ff : ffs)
        ffBytes += fs::file_size(ff, ec);
    const Report rep = [&](const std::string &label, uint64_t done, uint64_t total, int, int) { report(label, done, total); };
    std::vector<std::pair<fs::path, fs::path>> pairs;
    std::vector<fs::path> outs;
    const fs::path dstMain = fs::path(dstGameDir) / "main";
    fs::create_directories(dstMain, ec);
    for (const fs::path &p : iwds)
    {
        pairs.emplace_back(p, dstMain / p.filename());
        outs.push_back(dstMain / p.filename());
    }
    uint64_t done = 0;
    int files = 0;
    if (ffs.empty())
    {
        // nothing says what the maps use: copied whole
        for (const auto &pr : pairs)
            if (!fs::copy_file(pr.first, pr.second, fs::copy_options::overwrite_existing, ec))
            {
                err = "can't copy " + pr.first.string() + ": " + ec.message();
                return false;
            }
    }
    else if (!TrimArchives(pairs, ffs, done, bytes + ffBytes, files, (int)(pairs.size() + ffs.size()), rep, err))
        return false;
    std::vector<fs::path> written;
    for (const fs::path &o : outs)
        if (fs::exists(o, ec))
            written.push_back(o);
    uint64_t in = 0, out = 0;
    return CompressAll(written, rep, err, in, out);
}

// Trim Game Files has been done here: the mark a trim leaves, or archives the size of a trimmed import (an untrimmed
// Zombies import is about 7 GB, a trimmed one about 3, with Opus sounds under 1)
bool IsTrimmed(const std::string &dir)
{
    std::error_code ec;
    if (const fs::path main = Child(fs::path(dir), "main"); !main.empty() && fs::exists(main / "bo1_trimmed.txt", ec))
        return true;
    const uint64_t bytes = ArchiveBytes(dir);
    return bytes > 0 && bytes < 4500ull * 1024 * 1024;
}

uint64_t ArchiveBytes(const std::string &dir)
{
    uint64_t total = 0;
    std::error_code ec;
    if (const fs::path main = Child(fs::path(dir), "main"); !main.empty())
        for (const auto &f : fs::directory_iterator(main, ec))
            if (f.is_regular_file(ec) && IsIwd(f.path()))
                total += f.file_size(ec);
    return total;
}

void Shutdown()
{
    if (s_worker.joinable())
        s_worker.join();
}
} // namespace bo1import

// BOZportable: other games' installs (World at War, for the waw mod's converter): each root/<name> that passes check
std::vector<fs::path> BO1_FindInstalls(const std::vector<std::string> &names, const std::function<bool(const fs::path &)> &check)
{
    std::vector<fs::path> found;
    std::error_code ec;
    for (const fs::path &root : InstallRoots())
        for (const std::string &name : names)
        {
            const fs::path dir = root / name;
            if (fs::is_directory(dir, ec) && check(dir)
                && std::none_of(found.begin(), found.end(), [&](const fs::path &f) {
                       std::error_code eq;
                       return fs::equivalent(f, dir, eq);
                   }))
                found.push_back(dir.lexically_normal().make_preferred());
        }
    return found;
}
