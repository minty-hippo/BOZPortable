// BOZportable: the Kino theater's in-game YouTube browser.
//
// Buying the projection booth opens it (the server's "bo1_yt_prompt"); the player is frozen and safe from zombies
// while it is open (scr_mod_append.h, bo1_yt_player_session). It is drawn with the game's own HUD text and shapes, so
// it looks and works the same on every platform (the macOS build has no ImGui overlay).
//
//   Keyboard: type to search, Enter searches (or plays a pasted YouTube link), Up / Down pick a video, Enter plays it,
//             Ctrl+V pastes, Esc cancels (the 5000 points come back).
//   Controller: an on-screen keyboard (A types, X deletes, Y searches), quick searches above it, Y switches between
//             the keyboard and the results, A plays the chosen video, B cancels.
//
// A chosen video goes to the server as "bo1_yt_url <seconds> "<title>" "<link>"", the same command the old link box
// sent; the server queues it for everyone.
#include "cg_local_mp.h"
#include "cg_main_mp.h"
#include <cgame/cg_local.h>
#include <client/cl_keys.h>
#include <client_mp/cl_main_mp.h>
#include <client/cl_main.h>
#include <client/cl_gamepad.h>
#include <client/screen_placement.h>
#include <qcommon/common.h>
#include <ui/ui_main.h>
#include <ui/ui_atoms.h>
#include <ui/keycodes.h>
#include <win32/win_gamepad.h>
#include <win32/win_shared.h>
#include <gfx_d3d/r_material.h>
#include <universal/dvar.h>
#include "../theater_yt.h"
#include <portable/bo1_bottom.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

void __cdecl CL_AddReliableCommand(int localClientNum, const char *cmd);

// A line too long for its space, scrolling: it waits a moment at its start, then moves left a character at a time
// and comes round again after a gap. Returns the part to draw now (whole characters, so no clipping is needed).
// key: when it changes (another title) the scroll starts over.
std::string CG_YT_Marquee(const std::string &text, Font_s *font, float scale, float maxW, const void *key)
{
    if ((float)UI_TextWidth(text.c_str(), 0, font, scale) <= maxW)
        return text;
    static const void *s_key;
    static std::string s_text;
    static unsigned int s_since;
    const unsigned int now = Sys_Milliseconds();
    if (key != s_key || text != s_text)
    {
        s_key = key;
        s_text = text;
        s_since = now;
    }
    const std::string loop = text + "        " + text;
    const int cycle = (int)text.size() + 8;
    const int pauseSteps = 12, stepMs = 130;
    const int step = (int)((now - s_since) / stepMs) % (cycle + pauseSteps);
    const int start = step < pauseSteps ? 0 : step - pauseSteps;
    std::string out;
    for (size_t i = (size_t)start; i < loop.size(); ++i)
    {
        out += loop[i];
        if ((float)UI_TextWidth(out.c_str(), 0, font, scale) > maxW)
        {
            out.pop_back();
            break;
        }
    }
    return out;
}

namespace
{
// the server gives the player this long to choose (bo1_yt_timeout); the browser closes itself a moment before
constexpr int kChooseSeconds = 180;
constexpr int kMaxResults = 18;
constexpr int kRowsShown = 5;

enum Focus
{
    FOCUS_KEYS,    // the on-screen keyboard (controller)
    FOCUS_CHIPS,   // the quick searches
    FOCUS_RESULTS, // the video list
};

const char *const kChips[] = { "Music", "Gaming", "Comedy", "Movie Trailers", "CoD Zombies", "Paste Link" };
constexpr int kChipCount = sizeof(kChips) / sizeof(kChips[0]);

// the on-screen keyboard: four rows of ten keys, then SPACE (4 wide), DEL, CLEAR, SEARCH (2 each)
const char *const kKeyRows[4] = { "1234567890", "qwertyuiop", "asdfghjkl'", "zxcvbnm-.?" };
constexpr int kKeyCols = 10;

struct Browser
{
    bool open = false;
    unsigned int openedAt = 0;
    std::string query;
    std::string searchedQuery; // what the results are for
    Focus focus = FOCUS_KEYS;
    int keyRow = 1, keyCol = 0; // row 4 is the action row (col 0-3 SPACE, 4-5 DEL, 6-7 CLEAR, 8-9 SEARCH)
    int chip = 0;
    int sel = 0, scroll = 0;
    std::vector<TheaterYTResult> results;
    std::string message;   // a status line ("Searching...", "No videos found.")
    bool usingPad = false; // the last input came from a controller: the on-screen keyboard and pad hints show
    bool ctrlDown = false;
    // pad edges and repeat
    unsigned int padHeldSince[8] = {};
    unsigned int padLastRepeat[8] = {};
    bool padWas[8] = {};
};
Browser s_b;

// the search / link check running on a thread: its answer is picked up by the next frame (generation guards a
// browser closed and opened again in between)
std::mutex s_jobMx;
std::atomic<int> s_generation{ 0 };
std::atomic<bool> s_busy{ false };
struct JobResult
{
    bool ready = false;
    int generation = 0;
    bool isLink = false;
    std::vector<TheaterYTResult> results;
    std::string err;
    std::string linkUrl, linkTitle;
    int linkDur = 0;
} s_job;

bool LooksLikeLink(const std::string &q)
{
    return q.find("youtube.com") != std::string::npos || q.find("youtu.be") != std::string::npos;
}

std::string Trim(const std::string &s)
{
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos)
        return {};
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

void Close()
{
    s_b.open = false;
    ++s_generation;
    TheaterYT_SetPromptOpen(false);
}

void Submit(int durSec, const std::string &title, const std::string &url)
{
    char cmd[1024];
    const std::string t = TheaterYT_CleanText(title).substr(0, 200);
    Com_sprintf(cmd, sizeof(cmd), "bo1_yt_url %d \"%s\" \"%s\"", durSec > 0 ? durSec : 180, t.c_str(), url.c_str());
    CL_AddReliableCommand(0, cmd);
    Close();
}

void Cancel()
{
    CL_AddReliableCommand(0, "bo1_yt_cancel");
    Close();
}

void StartSearch(const std::string &rawQuery)
{
    const std::string q = Trim(rawQuery);
    if (q.empty() || s_busy.load())
        return;
    const int gen = s_generation.load();
    s_busy = true;
    if (LooksLikeLink(q))
    {
        if (!TheaterYT_UrlAllowed(q.c_str()))
        {
            s_busy = false;
            s_b.message = "That is not a YouTube link (https://www.youtube.com/... or https://youtu.be/...).";
            return;
        }
        s_b.message = "Checking the link...";
        std::thread([q, gen]() {
            int dur = 180;
            std::string title;
            TheaterYT_ProbeInfo(q.c_str(), dur, title);
            std::lock_guard<std::mutex> lk(s_jobMx);
            s_job = JobResult{};
            s_job.ready = true;
            s_job.generation = gen;
            s_job.isLink = true;
            s_job.linkUrl = q;
            s_job.linkTitle = title;
            s_job.linkDur = dur;
            s_busy = false;
        }).detach();
        return;
    }
    s_b.message = "Searching YouTube for \"" + q + "\"...";
    s_b.searchedQuery = q;
    std::thread([q, gen]() {
        std::vector<TheaterYTResult> res;
        std::string err;
        TheaterYT_Search(q.c_str(), kMaxResults, res, err);
        std::lock_guard<std::mutex> lk(s_jobMx);
        s_job = JobResult{};
        s_job.ready = true;
        s_job.generation = gen;
        s_job.results = std::move(res);
        s_job.err = err;
        s_busy = false;
    }).detach();
}

void PlaySelected();

void PickUp()
{
    std::lock_guard<std::mutex> lk(s_jobMx);
    if (!s_job.ready)
        return;
    s_job.ready = false;
    if (s_job.generation != s_generation.load() || !s_b.open)
        return;
    if (s_job.isLink)
    {
        Submit(s_job.linkDur, s_job.linkTitle, s_job.linkUrl);
        return;
    }
    s_b.results = std::move(s_job.results);
    {
        std::vector<std::string> ids;
        for (const auto &r : s_b.results)
            ids.push_back(r.id);
        TheaterYT_RequestThumbs(ids);
    }
    s_b.sel = 0;
    s_b.scroll = 0;
    s_b.message = s_b.results.empty() ? s_job.err : std::string();
    if (!s_b.results.empty())
        s_b.focus = FOCUS_RESULTS;
    // test switch: +set bo1_yt_browserpick <n> plays the n-th result (from 1) as Enter / A would
    const char *pick = Dvar_GetString("bo1_yt_browserpick");
    const int n = pick ? atoi(pick) : 0;
    if (n > 0 && n <= (int)s_b.results.size())
    {
        s_b.sel = n - 1;
        PlaySelected();
    }
}

void PlaySelected()
{
    if (s_b.sel < 0 || s_b.sel >= (int)s_b.results.size())
        return;
    const TheaterYTResult &r = s_b.results[s_b.sel];
    Submit(r.durSec, r.title, "https://www.youtube.com/watch?v=" + r.id);
}

void MoveSel(int d)
{
    if (s_b.results.empty())
        return;
    s_b.sel = std::max(0, std::min((int)s_b.results.size() - 1, s_b.sel + d));
    if (s_b.sel < s_b.scroll)
        s_b.scroll = s_b.sel;
    if (s_b.sel >= s_b.scroll + kRowsShown)
        s_b.scroll = s_b.sel - kRowsShown + 1;
}

void TypeChar(char c)
{
    if (s_b.query.size() < 120)
        s_b.query += c;
}

void Backspace()
{
    if (!s_b.query.empty())
        s_b.query.pop_back();
}

void Paste()
{
    std::string clip = Trim(TheaterYT_GetClipboard());
    std::string clean;
    for (char c : clip)
        if ((unsigned char)c >= 32 && (unsigned char)c < 127)
            clean += c;
    if (clean.empty())
    {
        s_b.message = "The clipboard is empty.";
        return;
    }
    s_b.query = clean.substr(0, 200);
    if (LooksLikeLink(s_b.query))
        StartSearch(s_b.query); // a pasted link plays straight away
}

void ActivateChip(int i)
{
    if (i == kChipCount - 1)
    {
        Paste();
        return;
    }
    s_b.query = kChips[i];
    StartSearch(s_b.query);
}

// the on-screen keyboard's action row: which action a column is on
int ActionAt(int col)
{
    return col < 4 ? 0 : col < 6 ? 1 : col < 8 ? 2 : 3; // SPACE, DEL, CLEAR, SEARCH
}

void PressKey()
{
    if (s_b.keyRow < 4)
    {
        TypeChar(kKeyRows[s_b.keyRow][s_b.keyCol]);
        return;
    }
    switch (ActionAt(s_b.keyCol))
    {
    case 0: TypeChar(' '); break;
    case 1: Backspace(); break;
    case 2: s_b.query.clear(); break;
    default: StartSearch(s_b.query); break;
    }
}

void NavKeys(int dx, int dy)
{
    if (dy < 0 && s_b.keyRow == 0)
    {
        s_b.focus = FOCUS_CHIPS;
        return;
    }
    if (s_b.keyRow == 4 && dx != 0)
    {
        // the action row moves a whole key at a time
        const int starts[4] = { 0, 4, 6, 8 };
        int a = ActionAt(s_b.keyCol) + dx;
        a = (a + 4) % 4;
        s_b.keyCol = starts[a];
        return;
    }
    s_b.keyCol = (s_b.keyCol + dx + kKeyCols) % kKeyCols;
    s_b.keyRow = std::max(0, std::min(4, s_b.keyRow + dy));
}

void PadButton(int b) // 0 up 1 down 2 left 3 right 4 A 5 B 6 X 7 Y
{
    s_b.usingPad = true;
    if (b == 5)
    {
        Cancel();
        return;
    }
    if (b == 7)
    {
        // Y: from the keyboard, search; from the results or the quick searches, back to the keyboard
        if (s_b.focus == FOCUS_KEYS && !Trim(s_b.query).empty() && Trim(s_b.query) != s_b.searchedQuery)
            StartSearch(s_b.query);
        else if (s_b.focus == FOCUS_KEYS && !s_b.results.empty())
            s_b.focus = FOCUS_RESULTS;
        else
            s_b.focus = FOCUS_KEYS;
        return;
    }
    switch (s_b.focus)
    {
    case FOCUS_KEYS:
        if (b == 0) NavKeys(0, -1);
        else if (b == 1) NavKeys(0, 1);
        else if (b == 2) NavKeys(-1, 0);
        else if (b == 3) NavKeys(1, 0);
        else if (b == 4) PressKey();
        else if (b == 6) Backspace();
        break;
    case FOCUS_CHIPS:
        if (b == 2) s_b.chip = (s_b.chip + kChipCount - 1) % kChipCount;
        else if (b == 3) s_b.chip = (s_b.chip + 1) % kChipCount;
        else if (b == 1) s_b.focus = s_b.results.empty() ? FOCUS_KEYS : FOCUS_RESULTS;
        else if (b == 4) ActivateChip(s_b.chip);
        else if (b == 6) s_b.focus = FOCUS_KEYS;
        break;
    case FOCUS_RESULTS:
        if (b == 0)
        {
            if (s_b.sel == 0)
                s_b.focus = FOCUS_CHIPS;
            else
                MoveSel(-1);
        }
        else if (b == 1) MoveSel(1);
        else if (b == 2) MoveSel(-kRowsShown);
        else if (b == 3) MoveSel(kRowsShown);
        else if (b == 4) PlaySelected();
        else if (b == 6) s_b.focus = FOCUS_KEYS;
        break;
    }
}

void SyncOpen()
{
    const bool want = TheaterYT_IsPromptOpen();
    if (want && !s_b.open)
    {
        const std::string keepQuery = s_b.searchedQuery;
        const std::vector<TheaterYTResult> keep = s_b.results; // the last search stays, to pick another from it
        s_b = Browser{};
        s_b.open = true;
        s_b.openedAt = Sys_Milliseconds();
        s_b.results = keep;
        s_b.searchedQuery = keepQuery;
        s_b.query = keepQuery;
        s_b.focus = keep.empty() ? FOCUS_KEYS : FOCUS_RESULTS;
        {
            std::vector<std::string> ids;
            for (const auto &r : keep)
                ids.push_back(r.id);
            TheaterYT_RequestThumbs(ids);
        }
        ++s_generation;
        Key_ClearStates(0); // nothing held from before (a key let go while the browser has it stays let go)
        // test switch: +set bo1_yt_browsertest "<search>" searches for it as the browser opens (+set
        // bo1_yt_browserpad 1 shows the controller layout)
        const char *test = Dvar_GetString("bo1_yt_browsertest");
        if (test && *test)
        {
            s_b.query = test;
            StartSearch(s_b.query);
        }
        const char *padTest = Dvar_GetString("bo1_yt_browserpad");
        if (padTest && atoi(padTest) == 1)
            s_b.usingPad = true;
    }
    else if (!want && s_b.open)
    {
        s_b.open = false;
        ++s_generation;
    }
    if (s_b.open && Sys_Milliseconds() - s_b.openedAt > (unsigned int)(kChooseSeconds - 1) * 1000u)
        Close(); // the server's own time is up: it refunds and lets the player go
}

// ---------------------------------------------------------------------------------------------------------------
// drawing (640x480 virtual units, centered on the screen)
const float kGold[4] = { 1.0f, 0.85f, 0.28f, 1.0f };
const float kWhite[4] = { 0.94f, 0.94f, 0.94f, 1.0f };
const float kDim[4] = { 0.66f, 0.66f, 0.68f, 1.0f };
const float kDark[4] = { 0.05f, 0.05f, 0.06f, 0.94f };
const float kPanel[4] = { 0.10f, 0.10f, 0.11f, 0.96f };
const float kRow[4] = { 0.15f, 0.15f, 0.16f, 0.95f };
const float kSel[4] = { 0.62f, 0.44f, 0.08f, 0.95f };
const float kRed[4] = { 0.80f, 0.12f, 0.10f, 1.0f };
const float kBlack[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
const float kC0[4] = { 0.0f, 0.0f, 0.0f, 0.45f };
const float kC1[4] = { 0.25f, 0.20f, 0.08f, 0.95f };
const float kC2[4] = { 0.4f, 0.4f, 0.42f, 1.0f };
const float kC3[4] = { 1.0f, 0.85f, 0.28f, 0.35f };
const float kC4[4] = { 1.0f, 0.93f, 0.7f, 1.0f };

struct Painter
{
    const ScreenPlacement *sp;
    Material *white;
    // the whole browser larger, about the screen's centre (a handheld's small screen: as big as it can be)
    float zoom = 1.0f;
    void Rect(float x, float y, float w, float h, const float *c) const
    {
        UI_DrawHandlePic(sp, x * zoom, y * zoom, w * zoom, h * zoom, 2, 2, c, white);
    }
    void Frame(float x, float y, float w, float h, float t, const float *c) const
    {
        Rect(x, y, w, t, c);
        Rect(x, y + h - t, w, t, c);
        Rect(x, y, t, h, c);
        Rect(x + w - t, y, t, h, c);
    }
    Font_s *FontFor(float scale) const { return UI_GetFontHandle(sp, 0, scale * zoom); }
    float Width(const char *t, float scale) const
    {
        return (float)UI_TextWidth(t, 0, FontFor(scale), scale * zoom) / zoom;
    }
    // y is the text's baseline
    void Text(const char *t, float x, float y, float scale, const float *c) const
    {
        UI_DrawText(sp, (char *)t, 0x7FFFFFFF, FontFor(scale), x * zoom, y * zoom, 2, 2, scale * zoom, c, 3);
    }
    // cut to maxW with "..." at the end
    std::string Fit(const std::string &s, float scale, float maxW) const
    {
        if (Width(s.c_str(), scale) <= maxW)
            return s;
        std::string t = s;
        while (!t.empty())
        {
            t.pop_back();
            const std::string u = t + "...";
            if (Width(u.c_str(), scale) <= maxW)
                return u;
        }
        return "...";
    }
    // the end of s that fits (a long search line scrolls to show where the typing is)
    std::string FitTail(const std::string &s, float scale, float maxW) const
    {
        if (Width(s.c_str(), scale) <= maxW)
            return s;
        size_t start = 0;
        while (start < s.size() && Width(("..." + s.substr(start)).c_str(), scale) > maxW)
            ++start;
        return "..." + s.substr(start);
    }
};

std::string Duration(int sec)
{
    char b[32];
    if (sec >= 3600)
        Com_sprintf(b, sizeof(b), "%d:%02d:%02d", sec / 3600, (sec / 60) % 60, sec % 60);
    else
        Com_sprintf(b, sizeof(b), "%d:%02d", sec / 60, sec % 60);
    return b;
}
} // namespace

bool CG_YTBrowser_IsOpen()
{
    return s_b.open;
}

// keyboard keys: true when the browser used it (the game never sees it). Releases always go on to the game, so no
// key is left held.
bool CG_YTBrowser_KeyEvent(int lc, int key, int down)
{
    if (lc != 0 || !s_b.open)
        return false;
    if (key == '`' || key == '~')
        return false; // the console
    if (key == K_CTRL)
        s_b.ctrlDown = down != 0;
    if (!down)
        return false;
    s_b.usingPad = false;
    switch (key)
    {
    case K_ESCAPE:
        Cancel();
        break;
    case K_ENTER:
    case K_KP_ENTER:
        if (!Trim(s_b.query).empty() && (s_b.results.empty() || Trim(s_b.query) != s_b.searchedQuery))
            StartSearch(s_b.query);
        else
            PlaySelected();
        break;
    case K_UPARROW:
        s_b.focus = FOCUS_RESULTS;
        MoveSel(-1);
        break;
    case K_DOWNARROW:
        s_b.focus = FOCUS_RESULTS;
        MoveSel(1);
        break;
    case K_PGUP:
    case K_MWHEELUP:
        s_b.focus = FOCUS_RESULTS;
        MoveSel(key == K_PGUP ? -kRowsShown : -1);
        break;
    case K_PGDN:
    case K_MWHEELDOWN:
        s_b.focus = FOCUS_RESULTS;
        MoveSel(key == K_PGDN ? kRowsShown : 1);
        break;
    case 'v':
        if (s_b.ctrlDown)
            Paste();
        break;
    default:
        break;
    }
    return true;
}

// typed characters (the keyboard's text): the search line
bool CG_YTBrowser_CharEvent(int lc, int ch)
{
    if (lc != 0 || !s_b.open)
        return false;
    if (ch == 8)
        Backspace();
    else if (ch == 22)
        Paste(); // Ctrl+V where the system sends it as a character
    else if (ch >= 32 && ch < 127 && ch != '`' && ch != '~' && !s_b.ctrlDown)
        TypeChar((char)ch);
    s_b.usingPad = false;
    return true;
}

// controller buttons don't reach the game while the browser is open (it polls the pad itself)
bool CG_YTBrowser_BlocksPad(int lc)
{
    return lc == 0 && s_b.open;
}

// every input frame: opens / closes with the server's prompt, picks up a finished search, reads the controller
void CG_YTBrowser_Input(int lc, int padIdx, bool padActive)
{
    if (lc != 0)
        return;
    SyncOpen();
    if (!s_b.open)
        return;
    PickUp();
    // a two-screen handheld: the search line is typed on the second screen's keyboard (launcher_main.cpp)
    if (s_b.open)
    {
        BO1_BottomWantText(BO1_BOTTOM_GAME, "YouTube: search, or paste a link", s_b.query);
        for (int k; s_b.open && (k = BO1_BottomTakeKey(BO1_BOTTOM_GAME)) != 0;)
        {
            s_b.usingPad = false;
            if (k == BO1_BOTTOMKEY_BACKSPACE)
                Backspace();
            else if (k == BO1_BOTTOMKEY_PASTE)
                Paste();
            else if (k == BO1_BOTTOMKEY_CANCEL)
                Cancel();
            else if (k == BO1_BOTTOMKEY_ENTER)
            {
                if (!Trim(s_b.query).empty() && (s_b.results.empty() || Trim(s_b.query) != s_b.searchedQuery))
                    StartSearch(s_b.query);
                else
                    PlaySelected();
            }
            else if (k >= 32 && k < 127)
                TypeChar((char)k);
        }
    }
    if (!s_b.open || !padActive)
        return;
    const unsigned int now = Sys_Milliseconds();
    const float lx = (float)GPad_GetStick(padIdx, GPAD_LX), ly = (float)GPad_GetStick(padIdx, GPAD_LY);
    const bool held[8] = {
        GPad_GetButton(padIdx, GPAD_UP) > 0.5f || ly > 0.6f,
        GPad_GetButton(padIdx, GPAD_DOWN) > 0.5f || ly < -0.6f,
        GPad_GetButton(padIdx, GPAD_LEFT) > 0.5f || lx < -0.6f,
        GPad_GetButton(padIdx, GPAD_RIGHT) > 0.5f || lx > 0.6f,
        GPad_GetButton(padIdx, GPAD_A) > 0.5f,
        GPad_GetButton(padIdx, GPAD_B) > 0.5f,
        GPad_GetButton(padIdx, GPAD_X) > 0.5f,
        GPad_GetButton(padIdx, GPAD_Y) > 0.5f,
    };
    for (int b = 0; b < 8 && s_b.open; ++b)
    {
        if (!held[b])
        {
            s_b.padWas[b] = false;
            continue;
        }
        if (!s_b.padWas[b])
        {
            // the browser can open with a button still down from buying (the use button): only a new press counts
            if (now - s_b.openedAt > 300)
                PadButton(b);
            s_b.padWas[b] = true;
            s_b.padHeldSince[b] = now;
            s_b.padLastRepeat[b] = now;
            continue;
        }
        // held: directions repeat, and the keyboard's delete (X)
        const bool repeats = b < 4 || b == 6;
        if (repeats && now - s_b.padHeldSince[b] > 380 && now - s_b.padLastRepeat[b] > 85)
        {
            s_b.padLastRepeat[b] = now;
            PadButton(b);
        }
    }
}

void CG_YTBrowser_Draw(int lc)
{
    if (lc != 0 || !s_b.open)
        return;
    Painter p{ &scrPlaceView[lc], Material_RegisterHandle("white", 7) };
    const float W = 500.0f, H = 372.0f;
#ifdef __ANDROID__
    p.zoom = std::min(632.0f / W, 472.0f / H); // a handheld's screen: the browser fills it (its text was too small)
#endif
    const float x0 = -W * 0.5f, y0 = -H * 0.5f;
    const float pad = 12.0f;
    const unsigned int now = Sys_Milliseconds();

    p.Rect(-320.0f, -240.0f, 640.0f, 480.0f, kC0);
    p.Rect(x0, y0, W, H, kDark);
    p.Frame(x0, y0, W, H, 1.0f, kC3);

    // header: a play badge, the title, the time left to choose
    float y = y0 + pad;
    p.Rect(x0 + pad, y, 26.0f, 18.0f, kRed);
    p.Text(">", x0 + pad + 9.0f, y + 14.0f, 0.26f, kWhite);
    p.Text("THEATER  YOUTUBE", x0 + pad + 34.0f, y + 15.0f, 0.30f, kWhite);
    {
        const int left = std::max(0, kChooseSeconds - (int)((now - s_b.openedAt) / 1000u));
        char t[64];
        Com_sprintf(t, sizeof(t), "%d:%02d to choose", left / 60, left % 60);
        p.Text(t, x0 + W - pad - p.Width(t, 0.22f), y + 14.0f, 0.22f, left <= 20 ? kRed : kDim);
    }
    y += 26.0f;

    // the search line
    {
        const float h = 24.0f;
        const bool focus = !s_b.usingPad || s_b.focus == FOCUS_KEYS;
        p.Rect(x0 + pad, y, W - pad * 2, h, kPanel);
        p.Frame(x0 + pad, y, W - pad * 2, h, 1.0f, focus ? kGold : kC2);
        const float tx = x0 + pad + 8.0f, maxW = W - pad * 2 - 16.0f;
        if (s_b.query.empty())
            p.Text("Search YouTube, or paste a link", tx, y + 17.0f, 0.24f, kDim);
        else
        {
            const std::string shown = p.FitTail(s_b.query, 0.24f, maxW - 8.0f);
            p.Text(shown.c_str(), tx, y + 17.0f, 0.24f, kWhite);
            if (focus && (now / 500u) % 2u == 0u)
                p.Rect(tx + p.Width(shown.c_str(), 0.24f) + 1.0f, y + 5.0f, 1.5f, 14.0f, kGold);
        }
        y += h + 6.0f;
    }

    // the quick searches
    {
        float cx = x0 + pad;
        for (int i = 0; i < kChipCount; ++i)
        {
            const float w = p.Width(kChips[i], 0.21f) + 16.0f;
            const bool sel = s_b.usingPad && s_b.focus == FOCUS_CHIPS && s_b.chip == i;
            p.Rect(cx, y, w, 17.0f, sel ? kSel : kRow);
            p.Text(kChips[i], cx + 8.0f, y + 13.0f, 0.21f, sel ? kWhite : kDim);
            cx += w + 5.0f;
        }
        y += 24.0f;
    }

    const float areaTop = y;
    TheaterYT_ThumbsBegin();
    if (s_b.usingPad && s_b.focus == FOCUS_KEYS)
    {
        // the on-screen keyboard
        const float gap = 3.0f;
        const float kw = (W - pad * 2 - gap * (kKeyCols - 1)) / kKeyCols, kh = 36.0f;
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < kKeyCols; ++c)
            {
                const float kx = x0 + pad + c * (kw + gap), ky = areaTop + r * (kh + gap);
                const bool sel = s_b.keyRow == r && s_b.keyCol == c;
                p.Rect(kx, ky, kw, kh, sel ? kSel : kRow);
                char t[2] = { (char)toupper((unsigned char)kKeyRows[r][c]), 0 };
                p.Text(t, kx + (kw - p.Width(t, 0.30f)) * 0.5f, ky + 25.0f, 0.30f, sel ? kWhite : kWhite);
            }
        const char *actions[4] = { "SPACE", "DELETE", "CLEAR", "SEARCH" };
        const int spans[4][2] = { { 0, 4 }, { 4, 2 }, { 6, 2 }, { 8, 2 } };
        const float ky = areaTop + 4 * (kh + gap);
        for (int a = 0; a < 4; ++a)
        {
            const float kx = x0 + pad + spans[a][0] * (kw + gap);
            const float w = spans[a][1] * kw + (spans[a][1] - 1) * gap;
            const bool sel = s_b.keyRow == 4 && ActionAt(s_b.keyCol) == a;
            p.Rect(kx, ky, w, kh, sel ? kSel : (a == 3 ? kC1 : kRow));
            p.Text(actions[a], kx + (w - p.Width(actions[a], 0.24f)) * 0.5f, ky + 23.0f, 0.24f, kWhite);
        }
    }
    else
    {
        // the results: a thumbnail (drawn by the renderer over the black box: TheaterYT_DrawThumbs), the title, the
        // channel and the length
        const float rowH = 46.0f, gap = 2.0f;
        if (s_b.results.empty())
        {
            const char *t = s_busy.load() ? "" : "Search for a video above, or pick a quick search.";
            p.Text(t, x0 + pad + 4.0f, areaTop + 20.0f, 0.23f, kDim);
        }
        for (int i = 0; i < kRowsShown; ++i)
        {
            const int idx = s_b.scroll + i;
            if (idx >= (int)s_b.results.size())
                break;
            const TheaterYTResult &r = s_b.results[idx];
            const float ry = areaTop + i * (rowH + gap);
            const bool sel = idx == s_b.sel && (s_b.focus == FOCUS_RESULTS || !s_b.usingPad);
            p.Rect(x0 + pad, ry, W - pad * 2, rowH, sel ? kSel : kRow);
            const float th = rowH - 6.0f, tw = th * 16.0f / 9.0f;
            const float thx = x0 + pad + 3.0f, thy = ry + 3.0f;
            p.Rect(thx, thy, tw, th, kBlack);
            {
                float rx = thx * p.zoom, rY = thy * p.zoom, rw = tw * p.zoom, rh = th * p.zoom;
                ScrPlace_ApplyRect(p.sp, &rx, &rY, &rw, &rh, 2, 2);
                TheaterYT_ThumbsAdd(r.id.c_str(), rx, rY, rw, rh);
            }
            const float tx = thx + tw + 9.0f, maxW = x0 + W - pad - 8.0f - tx;
            // the chosen video's title scrolls when it is too long; the others end in "..."
            const std::string title = sel ? CG_YT_Marquee(r.title, p.FontFor(0.24f), 0.24f, maxW, &s_b) : p.Fit(r.title, 0.24f, maxW);
            p.Text(title.c_str(), tx, ry + 19.0f, 0.24f, kWhite);
            std::string sub = Duration(r.durSec);
            if (!r.channel.empty())
                sub = r.channel + "   " + sub;
            p.Text(p.Fit(sub, 0.20f, maxW).c_str(), tx, ry + 36.0f, 0.20f, sel ? kC4 : kDim);
        }
        // a scroll bar when there are more
        if ((int)s_b.results.size() > kRowsShown)
        {
            const float trackH = kRowsShown * (rowH + gap) - gap;
            const float frac = (float)kRowsShown / (float)s_b.results.size();
            const float top = (float)s_b.scroll / (float)s_b.results.size();
            p.Rect(x0 + W - pad + 3.0f, areaTop, 3.0f, trackH, kRow);
            p.Rect(x0 + W - pad + 3.0f, areaTop + top * trackH, 3.0f, trackH * frac, kGold);
        }
    }

    TheaterYT_ThumbsEnd();

    // a status line and the controls
    {
        const float fy = y0 + H - 30.0f;
        if (!s_b.message.empty())
        {
            std::string m = s_b.message;
            if (s_busy.load())
                m += std::string(" ") + "|/-\\"[(now / 120u) % 4u];
            p.Text(p.Fit(m, 0.22f, W - pad * 2).c_str(), x0 + pad, fy, 0.22f, s_busy.load() ? kGold : kRed);
        }
        const char *help = s_b.usingPad
            ? (s_b.focus == FOCUS_KEYS ? "A type   X delete   Y search   B cancel (refund)"
                                       : "A play   Y keyboard   Left/Right page   B cancel (refund)")
            : "Type to search   Enter search / play   Up/Down choose   Ctrl+V paste   Esc cancel (refund)";
        p.Text(help, x0 + pad, y0 + H - 12.0f, 0.20f, kDim);
    }
}
