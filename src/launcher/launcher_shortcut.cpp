// BOZportable launcher: a desktop shortcut to the game, with BOZportable's own icon or one made from the game's pictures.
//
// BOZportable's icon is the exe's own. Otherwise the icon is one of the game's Zombies pictures, read from the player's imported
// .iwd archives (launcher_mapimage.cpp ReadGameImage), scaled to the usual icon sizes and written as
// <game>/launcher/bo1zombies.ico on their machine. The shortcut starts the launcher (BO1Zombies.exe with no arguments).
// The game and launcher windows always show BOZportable's icon.
#include "launcher_shortcut.h"
#include "launcher_mapimage.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <objbase.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <knownfolders.h>
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "uuid.lib")
#endif

namespace fs = std::filesystem;

namespace bo1l::shortcut
{
namespace
{
struct IconChoice
{
    const char *label;
    const char *image; // images/<image>.iwi in the game's archives
};
const IconChoice kIcons[] = {
    { "BOZportable", nullptr }, // the program's own icon (in the exe: res/bozportable.ico)
    { "Skull Medal", "zom_medals_skull_face" },
    { "Insta-Kill", "specialty_instakill_zombies" },
    { "Juggernog", "specialty_juggernaut_zombies" },
    { "Max Ammo", "zom_icon_bullets" },
    { "Theater Reel", "zom_icon_theater_reel" },
};
constexpr int kIconChoices = (int)(sizeof(kIcons) / sizeof(kIcons[0]));

const char *kIconFile = "bo1zombies.ico";

// box-filtered (when shrinking) or bilinear (when growing) resample of a square RGBA picture, in premultiplied alpha
// so transparent edges keep no dark fringe
std::vector<uint8_t> Resample(const std::vector<uint8_t> &src, int sw, int sh, int size)
{
    std::vector<uint8_t> out((size_t)size * size * 4, 0);
    const float sx = (float)sw / size, sy = (float)sh / size;
    auto texel = [&](int x, int y, float acc[4], float wgt) {
        x = std::clamp(x, 0, sw - 1);
        y = std::clamp(y, 0, sh - 1);
        const uint8_t *p = &src[((size_t)y * sw + x) * 4];
        const float a = p[3] / 255.0f;
        acc[0] += p[0] * a * wgt;
        acc[1] += p[1] * a * wgt;
        acc[2] += p[2] * a * wgt;
        acc[3] += p[3] * wgt;
    };
    for (int y = 0; y < size; ++y)
        for (int x = 0; x < size; ++x)
        {
            float acc[4] = { 0, 0, 0, 0 };
            if (sx >= 1.0f)
            {
                const int x0 = (int)(x * sx), x1 = std::max(x0 + 1, (int)((x + 1) * sx));
                const int y0 = (int)(y * sy), y1 = std::max(y0 + 1, (int)((y + 1) * sy));
                const float wgt = 1.0f / ((x1 - x0) * (y1 - y0));
                for (int yy = y0; yy < y1; ++yy)
                    for (int xx = x0; xx < x1; ++xx)
                        texel(xx, yy, acc, wgt);
            }
            else
            {
                const float fx = (x + 0.5f) * sx - 0.5f, fy = (y + 0.5f) * sy - 0.5f;
                const int ix = (int)std::floor(fx), iy = (int)std::floor(fy);
                const float tx = fx - ix, ty = fy - iy;
                texel(ix, iy, acc, (1 - tx) * (1 - ty));
                texel(ix + 1, iy, acc, tx * (1 - ty));
                texel(ix, iy + 1, acc, (1 - tx) * ty);
                texel(ix + 1, iy + 1, acc, tx * ty);
            }
            uint8_t *o = &out[((size_t)y * size + x) * 4];
            const float a = acc[3];
            o[3] = (uint8_t)std::clamp(a + 0.5f, 0.0f, 255.0f);
            for (int c = 0; c < 3; ++c)
                o[c] = a > 0.0f ? (uint8_t)std::clamp(acc[c] / (a / 255.0f) + 0.5f, 0.0f, 255.0f) : 0;
        }
    return out;
}

void Put16(std::vector<uint8_t> &v, uint32_t x)
{
    v.push_back((uint8_t)x);
    v.push_back((uint8_t)(x >> 8));
}

void Put32(std::vector<uint8_t> &v, uint32_t x)
{
    Put16(v, x & 0xFFFF);
    Put16(v, x >> 16);
}

// an .ico with 32-bit BMP images at the sizes Windows asks for (desktop, taskbar, title bar, Explorer views)
std::vector<uint8_t> MakeIco(const std::vector<uint8_t> &rgba, int w, int h)
{
    // centre it on a square canvas first (a tall picture keeps its proportions)
    const int side = std::max(w, h);
    std::vector<uint8_t> sq((size_t)side * side * 4, 0);
    for (int y = 0; y < h; ++y)
        memcpy(&sq[(((size_t)(y + (side - h) / 2)) * side + (side - w) / 2) * 4], &rgba[(size_t)y * w * 4], (size_t)w * 4);
    const int sizes[] = { 256, 128, 64, 48, 32, 24, 16 };
    const int count = (int)(sizeof(sizes) / sizeof(sizes[0]));
    std::vector<std::vector<uint8_t>> images;
    for (int s : sizes)
    {
        const std::vector<uint8_t> px = Resample(sq, side, side, s);
        std::vector<uint8_t> bmp;
        Put32(bmp, 40);       // BITMAPINFOHEADER
        Put32(bmp, s);
        Put32(bmp, s * 2);    // colour + mask
        Put16(bmp, 1);
        Put16(bmp, 32);
        Put32(bmp, 0);
        Put32(bmp, 0);
        Put32(bmp, 0);
        Put32(bmp, 0);
        Put32(bmp, 0);
        Put32(bmp, 0);
        for (int y = s - 1; y >= 0; --y) // bottom-up BGRA
            for (int x = 0; x < s; ++x)
            {
                const uint8_t *p = &px[((size_t)y * s + x) * 4];
                bmp.push_back(p[2]);
                bmp.push_back(p[1]);
                bmp.push_back(p[0]);
                bmp.push_back(p[3]);
            }
        const int maskRow = ((s + 31) / 32) * 4; // the AND mask: all visible (the alpha channel decides)
        bmp.insert(bmp.end(), (size_t)maskRow * s, 0);
        images.push_back(std::move(bmp));
    }
    std::vector<uint8_t> ico;
    Put16(ico, 0);
    Put16(ico, 1); // icon
    Put16(ico, (uint32_t)count);
    uint32_t offset = 6 + 16 * count;
    for (int i = 0; i < count; ++i)
    {
        ico.push_back((uint8_t)(sizes[i] >= 256 ? 0 : sizes[i]));
        ico.push_back((uint8_t)(sizes[i] >= 256 ? 0 : sizes[i]));
        ico.push_back(0);
        ico.push_back(0);
        Put16(ico, 1);
        Put16(ico, 32);
        Put32(ico, (uint32_t)images[i].size());
        Put32(ico, offset);
        offset += (uint32_t)images[i].size();
    }
    for (const auto &img : images)
        ico.insert(ico.end(), img.begin(), img.end());
    return ico;
}
} // namespace

int IconCount()
{
    return kIconChoices;
}

const char *IconLabel(int index)
{
    return kIcons[std::clamp(index, 0, kIconChoices - 1)].label;
}

void ApplyWindowIcon(void *hwnd, const std::string &launcherDir)
{
#ifdef _WIN32
    const std::string path = IconPath(launcherDir);
    if (!hwnd || path.empty())
        return;
    const std::wstring w = fs::path(path).wstring();
    HICON big = (HICON)LoadImageW(nullptr, w.c_str(), IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON),
                                  LR_LOADFROMFILE);
    HICON smallIcon = (HICON)LoadImageW(nullptr, w.c_str(), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                                    GetSystemMetrics(SM_CYSMICON), LR_LOADFROMFILE);
    if (big)
        SendMessageW((HWND)hwnd, WM_SETICON, ICON_BIG, (LPARAM)big);
    if (smallIcon)
        SendMessageW((HWND)hwnd, WM_SETICON, ICON_SMALL, (LPARAM)smallIcon);
#else
    (void)hwnd;
    (void)launcherDir;
#endif
}

std::string IconPath(const std::string &launcherDir)
{
    const fs::path p = fs::path(launcherDir) / kIconFile;
    std::error_code ec;
    return fs::exists(p, ec) ? p.string() : std::string();
}

#ifdef _WIN32
// the desktop's "Black Ops Zombies Portable" shortcut, starting exePath, with the icon in iconFile (an .ico, or the exe)
bool SaveShortcut(const std::string &exePath, const std::string &iconFile, const char *label, std::string &message)
{
    const fs::path icoPath = fs::path(iconFile);
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool ok = false;
    PWSTR desktop = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desktop)))
    {
        const fs::path lnk = fs::path(desktop) / L"Black Ops Zombies Portable.lnk";
        CoTaskMemFree(desktop);
        IShellLinkW *link = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, (void **)&link)))
        {
            const fs::path exe = fs::path(exePath);
            link->SetPath(exe.wstring().c_str());
            link->SetWorkingDirectory(exe.parent_path().wstring().c_str());
            link->SetIconLocation(icoPath.wstring().c_str(), 0);
            link->SetDescription(L"Black Ops Zombies Portable");
            IPersistFile *file = nullptr;
            if (SUCCEEDED(link->QueryInterface(IID_IPersistFile, (void **)&file)))
            {
                ok = SUCCEEDED(file->Save(lnk.wstring().c_str(), TRUE));
                file->Release();
            }
            link->Release();
        }
        if (ok)
        {
            // Explorer caches icons by path: tell it this one changed (a remade shortcut shows the new icon)
            SHChangeNotify(SHCNE_UPDATEITEM, SHCNF_PATHW, lnk.wstring().c_str(), nullptr);
            SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
        }
    }
    if (SUCCEEDED(init))
        CoUninitialize();
    message = ok ? std::string("Desktop shortcut made with the ") + label + " icon."
                 : "Could not make the desktop shortcut.";
    return ok;
}
#endif

bool CreateDesktopShortcut(const std::string &gameDir, const std::string &launcherDir, const std::string &exePath,
                           int icon, std::string &message)
{
    const IconChoice &choice = kIcons[std::clamp(icon, 0, kIconChoices - 1)];
    std::error_code ec;
    const fs::path icoPath = fs::path(launcherDir) / kIconFile;
    if (!choice.image)
    {
        // BOZportable's own icon: the exe's (a picture made for an earlier shortcut goes)
        fs::remove(icoPath, ec);
#ifdef _WIN32
        return SaveShortcut(exePath, exePath, choice.label, message);
#else
        message = "Desktop shortcuts are made on Windows.";
        return false;
#endif
    }
    int w = 0, h = 0;
    std::vector<uint8_t> rgba;
    if (!mapimage::ReadGameImage(gameDir, choice.image, w, h, rgba))
    {
        message = std::string("The game files have no ") + choice.label + " picture (import the game files first).";
        return false;
    }
    const std::vector<uint8_t> ico = MakeIco(rgba, w, h);
    fs::create_directories(launcherDir, ec);
    {
        FILE *f = nullptr;
#ifdef _WIN32
        _wfopen_s(&f, icoPath.wstring().c_str(), L"wb");
#else
        f = fopen(icoPath.string().c_str(), "wb");
#endif
        if (!f || fwrite(ico.data(), 1, ico.size(), f) != ico.size())
        {
            if (f)
                fclose(f);
            message = "Could not write the icon file " + icoPath.string() + ".";
            return false;
        }
        fclose(f);
    }
#ifdef _WIN32
    return SaveShortcut(exePath, icoPath.string(), choice.label, message);
#else
    message = "Icon saved to " + icoPath.string() + " (desktop shortcuts are made on Windows).";
    return true;
#endif
}
} // namespace bo1l::shortcut
