// BOZportable in-game Mods page (replaces the launcher's Mods tab). Opened from the portable settings panel.
// Lists the folders under <base>/mods, toggles them, and writes the enabled ones to mods/enabled.txt, which
// FS_Startup stacks through fs_mods on the next start.
#include <portable/local_clients.h>
#include "ui_shared.h"
#include "ui_atoms.h"
#include "ui_main.h"
#include <qcommon/common.h>
#include <universal/dvar.h>
#include <universal/q_shared.h>
#include <gfx_d3d/r_material.h>
#include <client/screen_placement.h>
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

namespace
{
struct ModEntry
{
    std::string name;
    bool enabled;
};

bool s_pageOpen;
int s_sel;
std::vector<ModEntry> s_mods;
bool s_dirty;

std::string BasePath()
{
    const dvar_s *d = Dvar_FindVar("fs_b");
    return d && d->current.string ? std::string((const char *)d->current.string) : std::string(".");
}

std::vector<std::string> ReadEnabled()
{
    std::vector<std::string> out;
    FILE *f = fopen((BasePath() + "/mods/enabled.txt").c_str(), "rb");
    if (!f)
        return out;
    char buf[512] = {};
    const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    std::string cur;
    for (size_t i = 0; i <= n; ++i)
    {
        const char c = buf[i];
        if (!c || c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == ',' || c == ';')
        {
            if (!cur.empty())
                out.push_back(cur);
            cur.clear();
        }
        else
            cur += c;
    }
    return out;
}

void Scan()
{
    s_mods.clear();
    const std::vector<std::string> enabled = ReadEnabled();
    std::error_code ec;
    for (const auto &entry : std::filesystem::directory_iterator(BasePath() + "/mods", ec))
    {
        if (!entry.is_directory(ec))
            continue;
        const std::string name = entry.path().filename().string();
        if (name.empty() || name[0] == '.')
            continue;
        s_mods.push_back({ name, std::find(enabled.begin(), enabled.end(), name) != enabled.end() });
    }
    std::sort(s_mods.begin(), s_mods.end(), [](const ModEntry &a, const ModEntry &b) { return a.name < b.name; });
}

void Save()
{
    std::string list;
    for (const ModEntry &m : s_mods)
        if (m.enabled)
            list += (list.empty() ? "" : " ") + m.name;
    if (FILE *f = fopen((BasePath() + "/mods/enabled.txt").c_str(), "wb"))
    {
        fwrite(list.data(), 1, list.size(), f);
        fclose(f);
    }
    s_dirty = true;
}
} // namespace

int BO1_Mods_EnabledCount()
{
    return (int)ReadEnabled().size();
}

void BO1_Mods_OpenPage(int localClientNum)
{
    (void)localClientNum;
    Scan();
    s_sel = 0;
    s_pageOpen = true;
}

bool BO1_Mods_HandleKey(int localClientNum, int key, int down)
{
    (void)localClientNum;
    if (!s_pageOpen)
        return false;
    if (!down)
        return true;
    const int count = (int)s_mods.size();
    if ((key == 154 || key == 183) && count)
        s_sel = (s_sel - 1 + count) % count;
    else if ((key == 155 || key == 189) && count)
        s_sel = (s_sel + 1) % count;
    else if ((key == 1 || key == 13 || key == 156 || key == 157 || key == 185 || key == 187) && count)
    {
        s_mods[s_sel].enabled = !s_mods[s_sel].enabled;
        Save();
    }
    else if (key == 2 || key == 27 || key == 4)
        s_pageOpen = false;
    return true;
}

void BO1_Mods_Draw(int localClientNum)
{
    if (!s_pageOpen || localClientNum != 0)
        return;
    const ScreenPlacement *scrPlace = &scrPlaceFull;
    Material *white = Material_RegisterHandle("white", 7);
    Font_s *font = UI_GetFontHandle(scrPlace, 0, 0.28f);
    const float panel[4] = { 0.03f, 0.04f, 0.06f, 0.95f };
    const float border[4] = { 0.78f, 0.60f, 0.18f, 0.90f };
    const float gold[4] = { 1.0f, 0.85f, 0.28f, 1.0f };
    const float text[4] = { 0.92f, 0.92f, 0.92f, 0.95f };
    const float dim[4] = { 0.6f, 0.6f, 0.6f, 0.95f };
    const float selBg[4] = { 0.75f, 0.55f, 0.12f, 0.35f };
    const float w = 360.0f, h = 300.0f, x0 = -w * 0.5f, y0 = -h * 0.5f;
    const float shade[4] = { 0.0f, 0.0f, 0.0f, 0.75f };
    UI_DrawHandlePic(scrPlace, 0.0f, 0.0f, 640.0f, 480.0f, 4, 4, shade, white);
    UI_DrawHandlePic(scrPlace, x0, y0, w, h, 2, 2, panel, white);
    UI_DrawHandlePic(scrPlace, x0, y0, w, 2.0f, 2, 2, border, white);
    UI_DrawHandlePic(scrPlace, x0, y0 + h - 2.0f, w, 2.0f, 2, 2, border, white);
    UI_DrawText(scrPlace, (char *)"MODS", 0x7FFFFFFF, font, x0 + 14.0f, y0 + 22.0f, 2, 2, 0.32f, gold, 3);
    if (s_mods.empty())
        UI_DrawText(scrPlace, (char *)"No mods found in the mods folder.", 0x7FFFFFFF, font, x0 + 14.0f, y0 + 50.0f, 2, 2, 0.26f,
                    dim, 3);
    const int visible = 14;
    const int first = std::clamp(s_sel - visible / 2, 0, std::max(0, (int)s_mods.size() - visible));
    for (int i = first; i < (int)s_mods.size() && i < first + visible; ++i)
    {
        const float y = y0 + 50.0f + (float)(i - first) * 16.0f;
        if (i == s_sel)
            UI_DrawHandlePic(scrPlace, x0 + 8.0f, y - 12.0f, w - 16.0f, 15.0f, 2, 2, selBg, white);
        const char *line = va("[%s]  %s", s_mods[i].enabled ? "x" : "  ", s_mods[i].name.c_str());
        UI_DrawText(scrPlace, (char *)line, 0x7FFFFFFF, font, x0 + 16.0f, y, 2, 2, 0.26f, i == s_sel ? gold : text, 3);
    }
    const char *footer = s_dirty ? "Restart the game to apply your changes.   B: back" : "A: enable / disable   B: back";
    UI_DrawText(scrPlace, (char *)footer, 0x7FFFFFFF, font, x0 + 14.0f, y0 + h - 10.0f, 2, 2, 0.22f, s_dirty ? gold : dim, 3);
}
