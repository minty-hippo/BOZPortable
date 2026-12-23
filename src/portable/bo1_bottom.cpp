// the second screen's keyboard: what wants text, and the keys typed for it (bo1_bottom.h)
#include "bo1_bottom.h"

#include <chrono>
#include <deque>
#include <atomic>
#include <cstring>
#include <mutex>

namespace
{
std::mutex g_mx;
int g_asker;
std::string g_title, g_text;
std::chrono::steady_clock::time_point g_askedAt;
std::deque<std::pair<int, int>> g_keys; // asker, key
std::vector<BO1BottomPlayer> g_team;
BO1BottomTheater g_theater;
std::chrono::steady_clock::time_point g_theaterAt;
std::chrono::steady_clock::time_point g_teamAt;
} // namespace

void BO1_BottomWantText(int asker, const char *title, const std::string &text)
{
    std::lock_guard<std::mutex> lk(g_mx);
    g_asker = asker;
    g_title = title ? title : "";
    g_text = text;
    g_askedAt = std::chrono::steady_clock::now();
}

bool BO1_BottomTextWanted(int *asker, std::string *title, std::string *text)
{
    std::lock_guard<std::mutex> lk(g_mx);
    if (!g_asker || std::chrono::steady_clock::now() - g_askedAt > std::chrono::milliseconds(400))
        return false;
    *asker = g_asker;
    *title = g_title;
    *text = g_text;
    return true;
}

void BO1_BottomPushKey(int asker, int key)
{
    std::lock_guard<std::mutex> lk(g_mx);
    if (g_keys.size() < 256)
        g_keys.push_back({ asker, key });
}

int BO1_BottomTakeKey(int asker)
{
    std::lock_guard<std::mutex> lk(g_mx);
    for (auto it = g_keys.begin(); it != g_keys.end(); ++it)
        if (it->first == asker)
        {
            const int k = it->second;
            g_keys.erase(it);
            return k;
        }
    // keys for someone who no longer asks are dropped once a moment has passed
    if (std::chrono::steady_clock::now() - g_askedAt > std::chrono::seconds(2))
        g_keys.clear();
    return 0;
}

void BO1_BottomSetTeam(const std::vector<BO1BottomPlayer> &team)
{
    std::lock_guard<std::mutex> lk(g_mx);
    g_team = team;
    g_teamAt = std::chrono::steady_clock::now();
}

bool BO1_BottomGetTeam(std::vector<BO1BottomPlayer> *team)
{
    std::lock_guard<std::mutex> lk(g_mx);
    if (g_team.empty() || std::chrono::steady_clock::now() - g_teamAt > std::chrono::seconds(1))
        return false;
    *team = g_team;
    return true;
}

char BO1_BottomPerkLetter(const char *m)
{
    if (!m || strncmp(m, "specialty_", 10) != 0 || !strstr(m, "_zombies"))
        return 0;
    static const struct
    {
        const char *part;
        char letter;
    } kPerks[] = { { "juggernaut", 'J' }, { "quickrevive", 'Q' }, { "fastreload", 'S' }, { "doubletap", 'D' },
                   { "marathon", 'M' },   { "divetonuke", 'P' },  { "specialty_ads_", 'X' }, { "extraprimary", 'K' }, { "three_guns", 'K' } };
    for (const auto &p : kPerks)
        if (strstr(m, p.part))
            return p.letter;
    return 0;
}

namespace
{
std::atomic<bool> g_active{ false };
}
void BO1_BottomSetActive(bool active)
{
    g_active = active;
}
bool BO1_BottomActive()
{
    return g_active;
}

void BO1_BottomSetTheater(const BO1BottomTheater &t)
{
    std::lock_guard<std::mutex> lk(g_mx);
    g_theater = t;
    g_theaterAt = std::chrono::steady_clock::now();
}

bool BO1_BottomGetTheater(BO1BottomTheater *t)
{
    std::lock_guard<std::mutex> lk(g_mx);
    if (std::chrono::steady_clock::now() - g_theaterAt > std::chrono::milliseconds(500))
        return false;
    *t = g_theater;
    return true;
}

const char *BO1_BottomPerkMaterial(char letter)
{
    switch (letter)
    {
    case 'J': return "specialty_juggernaut_zombies";
    case 'Q': return "specialty_quickrevive_zombies";
    case 'S': return "specialty_fastreload_zombies";
    case 'D': return "specialty_doubletap_zombies";
    case 'M': return "specialty_marathon_zombies";
    case 'P': return "specialty_divetonuke_zombies";
    case 'X': return "specialty_ads_zombies";
    case 'K': return "specialty_three_guns_zombies"; // Mule Kick's icon image (its material is ..._extraprimaryweapon_...)
    }
    return nullptr;
}
