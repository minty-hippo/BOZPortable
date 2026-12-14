// BOZportable first-run setup (replaces the launcher's "Assets & Setup" tab).
//
// Before the engine starts, check that the game folder holds the retail Black Ops files the Zombies port needs. If
// not, find a retail install (Steam on Windows, or ask with a folder picker), then copy (or hard-link, when on the same
// drive) the Zombies files into the game folder with a small progress window. Uses SDL3 only, so the same code runs
// on Windows and macOS. Mirrors pack_zombies.py / zombies_manifest.json.
#include <SDL3/SDL.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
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

std::vector<fs::path> CandidateInstalls()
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
    }
#endif
    std::vector<fs::path> found;
    std::error_code ec;
    for (const fs::path &root : roots)
        for (const char *name : { "Call of Duty Black Ops", "Call of Duty: Black Ops" })
        {
            const fs::path dir = root / name;
            if (fs::is_directory(dir, ec) && HasCoreFiles(dir))
                found.push_back(dir);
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

bool RunImport(const fs::path &retail, const fs::path &dest)
{
    DropDanglingLinks(dest);
    const std::vector<Job> jobs = PlanImport(retail);
    uintmax_t total = 0;
    for (const Job &j : jobs)
        total += j.size;
    SDL_Window *window = SDL_CreateWindow("BO1 Zombies - importing game files", 640, 160, 0);
    SDL_Renderer *renderer = window ? SDL_CreateRenderer(window, nullptr) : nullptr;
    uintmax_t done = 0;
    std::error_code ec;
    bool ok = true;
    for (size_t i = 0; i < jobs.size() && ok; ++i)
    {
        const Job &j = jobs[i];
        const fs::path target = dest / j.rel;
        fs::create_directories(target.parent_path(), ec);
        fs::remove(target, ec);
        ec.clear();
        fs::create_hard_link(j.src, target, ec); // same drive: instant and no extra space
        if (ec)
        {
            ec.clear();
            fs::copy_file(j.src, target, fs::copy_options::overwrite_existing, ec);
            if (ec)
            {
                SDL_Log("import: %s: %s", j.rel.string().c_str(), ec.message().c_str());
                ok = false;
            }
        }
        done += j.size;
        SDL_Event ev;
        while (SDL_PollEvent(&ev))
        {
        }
        if (renderer)
        {
            SDL_SetRenderDrawColor(renderer, 14, 12, 12, 255);
            SDL_RenderClear(renderer);
            SDL_SetRenderDrawColor(renderer, 220, 210, 190, 255);
            SDL_RenderDebugText(renderer, 20, 24, "Importing Black Ops Zombies files from your install...");
            SDL_RenderDebugText(renderer, 20, 44, j.rel.string().c_str());
            SDL_FRect bg = { 20, 80, 600, 24 };
            SDL_SetRenderDrawColor(renderer, 60, 20, 18, 255);
            SDL_RenderFillRect(renderer, &bg);
            SDL_FRect bar = { 20, 80, total ? 600.0f * (float)((double)done / (double)total) : 600.0f, 24 };
            SDL_SetRenderDrawColor(renderer, 170, 30, 22, 255);
            SDL_RenderFillRect(renderer, &bar);
            char line[96];
            snprintf(line, sizeof(line), "%zu / %zu files  (%.1f / %.1f GB)", i + 1, jobs.size(), done / 1073741824.0,
                     total / 1073741824.0);
            SDL_SetRenderDrawColor(renderer, 220, 210, 190, 255);
            SDL_RenderDebugText(renderer, 20, 120, line);
            SDL_RenderPresent(renderer);
        }
    }
    if (renderer)
        SDL_DestroyRenderer(renderer);
    if (window)
        SDL_DestroyWindow(window);
    return ok && HasCoreFiles(dest);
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
        DropDanglingLinks(fs::path(dest));
        const std::vector<Job> jobs = PlanImport(fs::path(source));
        uint64_t total = 0;
        for (const Job &j : jobs)
            total += j.size;
        {
            std::lock_guard<std::mutex> lk(s_mx);
            s_status.totalFiles = (int)jobs.size();
            s_status.totalBytes = total;
        }
        bool ok = !jobs.empty();
        std::string err = jobs.empty() ? "No Black Ops files found in that folder." : "";
        uint64_t done = 0;
        std::error_code ec;
        int linked = 0;
        for (size_t i = 0; i < jobs.size() && ok; ++i)
        {
            const Job &j = jobs[i];
            {
                std::lock_guard<std::mutex> lk(s_mx);
                s_status.current = j.rel.string();
            }
            const fs::path target = fs::path(dest) / j.rel;
            fs::create_directories(target.parent_path(), ec);
            // already there with the same size (a re-import): keep it
            std::error_code e2;
            if (fs::exists(target, e2) && fs::file_size(target, e2) == j.size && !e2)
            {
                done += j.size;
            }
            else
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
                        ok = false;
                    }
                }
                done += j.size;
            }
            std::lock_guard<std::mutex> lk(s_mx);
            s_status.files = (int)i + 1;
            s_status.doneBytes = done;
        }
        if (ok && !::HasCoreFiles(fs::path(dest)))
        {
            ok = false;
            err = "The import finished but the core files are still missing.";
        }
        std::lock_guard<std::mutex> lk(s_mx);
        s_status.running = false;
        s_status.finished = true;
        s_status.ok = ok;
        s_status.error = err;
        s_status.linked = linked;
    });
}

void Shutdown()
{
    if (s_worker.joinable())
        s_worker.join();
}
} // namespace bo1import
