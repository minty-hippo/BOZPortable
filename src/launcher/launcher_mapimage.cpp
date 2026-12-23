// BOZportable launcher: the maps' lobby pictures, read from the game's own .iwd archives.
//
// Each Zombies map has the picture the game's own lobby shows for it (its preview_zombie_* material: images/zombie_theater,
// zombie_cosmo, ..., and loadscreen_zombie_<map>_mini for the four Rezurrection maps), in the player's imported game
// files (nothing of the game ships with the launcher). A map without one falls back to its loading screen. A background thread walks the archives once (later archives override
// earlier ones, as in the game), reads the pictures and decodes them (DXT1/3/5) to RGBA; the render thread turns a
// decoded picture into a texture the first time it is drawn.
#include "launcher_mapimage.h"

#include <qcommon/unzip.h>

#include <SDL3/SDL.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <filesystem>
#include <map>
#include <mutex>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace bo1l::mapimage
{
namespace
{
struct Picture
{
    int w = 0, h = 0;
    std::vector<uint8_t> rgba;
    SDL_Texture *texture = nullptr;
};

std::mutex g_mx;
std::map<std::string, Picture> g_pictures; // by map zone name
std::thread g_worker;
std::atomic<bool> g_stop{ false };

// the zone name -> the pictures it can use, best first: the lobby preview, then the loading screen
// ("zombie_cod5_factory" -> "loadscreen_zombie_factory_mini", "loadscreen_zombie_factory")
std::vector<std::string> PictureNames(const std::string &ff)
{
    if (ff == "zombietron")
        return { "loadscreen_zombie_deadops" };
    static const std::map<std::string, std::string> kLobby = {
        { "zombie_theater", "zombie_theater" },     { "zombie_pentagon", "zombie_pentagon" },
        { "zombie_cosmodrome", "zombie_cosmo" },    { "zombie_coast", "zombie_coast" },
        { "zombie_temple", "zombie_temple" },       { "zombie_moon", "zombie_moon" },
    };
    std::string s = ff;
    const bool cod5 = s.rfind("zombie_cod5_", 0) == 0;
    for (const char *prefix : { "zombie_cod5_", "zombie_" })
        if (s.rfind(prefix, 0) == 0)
        {
            s = s.substr(strlen(prefix));
            break;
        }
    std::vector<std::string> names;
    if (auto it = kLobby.find(ff); it != kLobby.end())
        names.push_back(it->second);
    if (cod5)
        names.push_back("loadscreen_zombie_" + s + "_mini");
    names.push_back("loadscreen_zombie_" + s);
    return names;
}

const char *const kMaps[] = { "zombie_theater", "zombie_pentagon", "zombietron", "zombie_cosmodrome", "zombie_coast",
                              "zombie_temple", "zombie_moon", "zombie_cod5_prototype", "zombie_cod5_asylum",
                              "zombie_cod5_sumpf", "zombie_cod5_factory" };

void Rgb565(uint16_t c, uint8_t out[3])
{
    out[0] = (uint8_t)(((c >> 11) & 31) * 255 / 31);
    out[1] = (uint8_t)(((c >> 5) & 63) * 255 / 63);
    out[2] = (uint8_t)((c & 31) * 255 / 31);
}

// one 4x4 colour block (DXT1 layout); alpha from DXT1's 1-bit mode unless the format carries its own
void ColorBlock(const uint8_t *b, bool dxt1, uint8_t out[16][4])
{
    const uint16_t c0 = (uint16_t)(b[0] | (b[1] << 8)), c1 = (uint16_t)(b[2] | (b[3] << 8));
    uint8_t pal[4][4];
    Rgb565(c0, pal[0]);
    Rgb565(c1, pal[1]);
    pal[0][3] = pal[1][3] = 255;
    if (c0 > c1 || !dxt1)
    {
        for (int k = 0; k < 3; ++k)
        {
            pal[2][k] = (uint8_t)((2 * pal[0][k] + pal[1][k]) / 3);
            pal[3][k] = (uint8_t)((pal[0][k] + 2 * pal[1][k]) / 3);
        }
        pal[2][3] = pal[3][3] = 255;
    }
    else
    {
        for (int k = 0; k < 3; ++k)
        {
            pal[2][k] = (uint8_t)((pal[0][k] + pal[1][k]) / 2);
            pal[3][k] = 0;
        }
        pal[2][3] = 255;
        pal[3][3] = 0;
    }
    const uint32_t bits = (uint32_t)b[4] | ((uint32_t)b[5] << 8) | ((uint32_t)b[6] << 16) | ((uint32_t)b[7] << 24);
    for (int i = 0; i < 16; ++i)
        memcpy(out[i], pal[(bits >> (2 * i)) & 3], 4);
}

// IWI (Black Ops: version 13, 48-byte header, mip levels smallest first) -> the largest level as RGBA
bool DecodeIwi(const std::vector<uint8_t> &file, Picture &pic)
{
    if (file.size() < 48 || memcmp(file.data(), "IWi", 3) != 0)
        return false;
    const int format = file[4];
    const int w = file[6] | (file[7] << 8), h = file[8] | (file[9] << 8);
    const int blockBytes = format == 11 ? 8 : (format == 12 || format == 13) ? 16 : 0;
    if (!blockBytes || w < 4 || h < 4 || w > 4096 || h > 4096)
        return false;
    const size_t top = (size_t)(w / 4) * (size_t)(h / 4) * (size_t)blockBytes;
    if (file.size() < 48 + top)
        return false;
    const uint8_t *src = file.data() + file.size() - top;
    pic.w = w;
    pic.h = h;
    pic.rgba.assign((size_t)w * h * 4, 255);
    for (int by = 0; by < h / 4; ++by)
        for (int bx = 0; bx < w / 4; ++bx, src += blockBytes)
        {
            uint8_t px[16][4];
            ColorBlock(src + (blockBytes == 16 ? 8 : 0), format == 11, px);
            if (format == 12) // DXT3: explicit 4-bit alpha
                for (int i = 0; i < 16; ++i)
                    px[i][3] = (uint8_t)(((src[i / 2] >> ((i & 1) * 4)) & 15) * 17);
            else if (format == 13) // DXT5: interpolated alpha
            {
                uint8_t a[8] = { src[0], src[1] };
                if (a[0] > a[1])
                    for (int k = 1; k < 7; ++k)
                        a[k + 1] = (uint8_t)(((7 - k) * a[0] + k * a[1]) / 7);
                else
                {
                    for (int k = 1; k < 5; ++k)
                        a[k + 1] = (uint8_t)(((5 - k) * a[0] + k * a[1]) / 5);
                    a[6] = 0;
                    a[7] = 255;
                }
                uint64_t bits = 0;
                for (int k = 0; k < 6; ++k)
                    bits |= (uint64_t)src[2 + k] << (8 * k);
                for (int i = 0; i < 16; ++i)
                    px[i][3] = a[(bits >> (3 * i)) & 7];
            }
            for (int i = 0; i < 16; ++i)
                memcpy(&pic.rgba[(((size_t)(by * 4 + i / 4)) * w + bx * 4 + i % 4) * 4], px[i], 4);
        }
    return true;
}

void Load(std::string gameDir)
{
    struct Want
    {
        std::string map;
        int rank; // 0 = the lobby picture
    };
    std::map<std::string, Want> wanted; // "images/zombie_cosmo.iwi" -> map, rank
    for (const char *m : kMaps)
    {
        const auto names = PictureNames(m);
        for (size_t i = 0; i < names.size(); ++i)
            wanted["images/" + names[i] + ".iwi"] = { m, (int)i };
    }
    std::map<std::string, int> haveRank; // map -> rank of the picture it has
    std::vector<fs::path> iwds;
    std::error_code ec;
    for (const auto &e : fs::directory_iterator(fs::path(gameDir) / "main", ec))
    {
        std::string ext = e.path().extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
        if (e.is_regular_file(ec) && ext == ".iwd")
            iwds.push_back(e.path());
    }
    std::sort(iwds.begin(), iwds.end());
    // newest archive first: the first one that has a given picture wins; a better-ranked picture replaces a worse one
    for (auto it = iwds.rbegin(); it != iwds.rend() && !wanted.empty() && !g_stop; ++it)
    {
        unzFile z = unzOpen(it->string().c_str());
        if (!z)
            continue;
        for (int r = unzGoToFirstFile(z); r == UNZ_OK && !wanted.empty() && !g_stop; r = unzGoToNextFile(z))
        {
            char name[260];
            unz_file_info info;
            if (unzGetCurrentFileInfo(z, &info, name, sizeof(name), nullptr, 0, nullptr, 0) != UNZ_OK)
                continue;
            std::string n = name;
            std::transform(n.begin(), n.end(), n.begin(), ::tolower);
            std::replace(n.begin(), n.end(), '\\', '/');
            auto w = wanted.find(n);
            if (w == wanted.end() || info.uncompressed_size > (64u << 20))
                continue;
            std::vector<uint8_t> file(info.uncompressed_size);
            bool ok = unzOpenCurrentFile(z) == UNZ_OK;
            ok = ok && unzReadCurrentFile(z, file.data(), (unsigned)file.size()) == (int)file.size();
            unzCloseCurrentFile(z);
            Picture pic;
            auto have = haveRank.find(w->second.map);
            if (ok && (have == haveRank.end() || w->second.rank < have->second) && DecodeIwi(file, pic))
            {
                haveRank[w->second.map] = w->second.rank;
                std::lock_guard<std::mutex> lk(g_mx);
                g_pictures[w->second.map] = std::move(pic);
            }
            wanted.erase(w);
        }
        unzClose(z);
    }
}
} // namespace

bool ReadGameImage(const std::string &gameDir, const std::string &name, int &w, int &h, std::vector<uint8_t> &rgba)
{
    std::vector<fs::path> iwds;
    std::error_code ec;
    for (const auto &e : fs::directory_iterator(fs::path(gameDir) / "main", ec))
    {
        std::string ext = e.path().extension().string();
        std::transform(ext.begin(), ext.end(), ext.begin(), ::tolower);
        if (e.is_regular_file(ec) && ext == ".iwd")
            iwds.push_back(e.path());
    }
    std::sort(iwds.begin(), iwds.end());
    std::string want = "images/" + name + ".iwi";
    std::transform(want.begin(), want.end(), want.begin(), ::tolower);
    for (auto it = iwds.rbegin(); it != iwds.rend(); ++it) // newest archive first, as the game reads them
    {
        unzFile z = unzOpen(it->string().c_str());
        if (!z)
            continue;
        for (int r = unzGoToFirstFile(z); r == UNZ_OK; r = unzGoToNextFile(z))
        {
            char entry[260];
            unz_file_info info;
            if (unzGetCurrentFileInfo(z, &info, entry, sizeof(entry), nullptr, 0, nullptr, 0) != UNZ_OK)
                continue;
            std::string n = entry;
            std::transform(n.begin(), n.end(), n.begin(), ::tolower);
            std::replace(n.begin(), n.end(), '\\', '/');
            if (n != want || info.uncompressed_size > (64u << 20))
                continue;
            std::vector<uint8_t> file(info.uncompressed_size);
            bool ok = unzOpenCurrentFile(z) == UNZ_OK;
            ok = ok && unzReadCurrentFile(z, file.data(), (unsigned)file.size()) == (int)file.size();
            unzCloseCurrentFile(z);
            Picture pic;
            if (ok && DecodeIwi(file, pic))
            {
                unzClose(z);
                w = pic.w;
                h = pic.h;
                rgba = std::move(pic.rgba);
                return true;
            }
            break;
        }
        unzClose(z);
    }
    return false;
}

void Start(const std::string &gameDir)
{
    Shutdown();
    g_stop = false;
    g_worker = std::thread(Load, gameDir);
}

SDL_Texture *Get(SDL_Renderer *renderer, const std::string &mapFf)
{
    std::lock_guard<std::mutex> lk(g_mx);
    auto it = g_pictures.find(mapFf);
    if (it == g_pictures.end())
        return nullptr;
    Picture &p = it->second;
    if (!p.texture && !p.rgba.empty())
    {
        p.texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, p.w, p.h);
        if (p.texture)
        {
            SDL_UpdateTexture(p.texture, nullptr, p.rgba.data(), p.w * 4);
            SDL_SetTextureScaleMode(p.texture, SDL_SCALEMODE_LINEAR);
        }
#ifndef __ANDROID__ // (Android keeps the pixels: the textures are made again for the second screen's renderer)
        p.rgba.clear();
        p.rgba.shrink_to_fit();
#endif
    }
    return p.texture;
}

void Shutdown()
{
    g_stop = true;
    if (g_worker.joinable())
        g_worker.join();
    std::lock_guard<std::mutex> lk(g_mx);
    for (auto &kv : g_pictures)
        if (kv.second.texture)
            SDL_DestroyTexture(kv.second.texture);
    g_pictures.clear();
}

void DropTextures()
{
    std::lock_guard<std::mutex> lk(g_mx);
    for (auto &kv : g_pictures)
    {
        if (kv.second.texture)
            SDL_DestroyTexture(kv.second.texture);
        kv.second.texture = nullptr;
    }
}
} // namespace bo1l::mapimage
