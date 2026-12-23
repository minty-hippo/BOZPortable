// BOZportable launcher: the flickering red numbers from the original game's main menu, as the launcher's background.
//
// In the original main menu (zone frontend.ff) the interrogation room is full of particle "clouds" of tiny red nixie
// digits. maps/createfx/frontend_fx.gsc places fx_misc_nix_numbers_pc at ten spots on the floor,
// fx_misc_nix_numbers_cl_pc at nine on the ceiling and one fx_misc_nix_numbers_mover. The values below are read from
// those effects' FxElemDefs:
//  - _pc / _cl_pc: five looping elems, each spawning a cloud of 32 digits every 50/70/80/100/100 ms that lives 50 ms,
//    somewhere in a box in front of the emitter; the cloud's radius is 44-60 units, each digit 1x2 units, alpha 55-144.
//    Clouds blink in and out constantly: that's the flicker.
//  - _mover: five looping elems, a cloud of 16 digits every 1.75-2 s that lives 7.5-12 s, drifting forward at
//    13-25 units/s and fading in over its first second or two.
// The digits are the game's own texture (images/fxt_misc_nixnumbers.iwi, red on black, drawn additively), read from
// the game's .iwd files: nothing from the game is shipped with the launcher. The room's camera isn't in the effect
// data, so a fixed view across the room stands in for it.
#include "launcher_numbers.h"
#include "launcher_mapimage.h"

#include <SDL3/SDL.h>
#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <random>
#include <thread>
#include <vector>

namespace bo1l::numbers
{
namespace
{
struct Range
{
    float base, amp; // base + random * amp, as the game's FxFloatRange
};

struct ElemDef
{
    int intervalMs;
    int delayAmpMs;
    Range box[3]; // spawn origin, emitter space (forward, left, up)
    int lifeMs, lifeAmpMs;
    int count;        // digits in the cloud
    Range radius;     // cloud radius
    Range alpha;      // 0..255
    Range speed;      // forward, units per ms (movers)
    int fadeInMs;     // movers fade in
};

// fx_misc_nix_numbers_pc (and _cl_pc, which only differs in the spawn delays)
const ElemDef kFlicker[5] = {
    { 50, 0, { { -62, 124 }, { -62, 124 }, { 62, 20 } }, 50, 0, 32, { 60, -16 }, { 55, 89 }, { 0, 0 }, 0 },
    { 70, 50, { { -52, 104 }, { -52, 104 }, { 52, 10 } }, 50, 0, 32, { 60, -16 }, { 55, 89 }, { 0, 0 }, 0 },
    { 80, 80, { { -57, 114 }, { -57, 114 }, { 57, 10 } }, 50, 0, 32, { 60, -16 }, { 55, 89 }, { 0, 0 }, 0 },
    { 100, 100, { { -42, 84 }, { -42, 84 }, { 42, 40 } }, 50, 0, 32, { 60, -16 }, { 55, 89 }, { 0, 0 }, 0 },
    { 100, 100, { { -42, 84 }, { -42, 84 }, { 42, 40 } }, 50, 0, 32, { 60, -16 }, { 55, 89 }, { 0, 0 }, 0 },
};

// fx_misc_nix_numbers_mover
const ElemDef kMover[5] = {
    { 1750, 0, { { 0, 150 }, { -50, 100 }, { 60, 20 } }, 10500, 1500, 16, { 78, -34 }, { 140, 17 }, { 0.0135f, 0.0115f },
      1800 },
    { 2000, 0, { { 20, 130 }, { -50, 100 }, { 60, 20 } }, 8500, 1000, 16, { 78, -34 }, { 140, 17 }, { 0.0135f, 0.0115f },
      1800 },
    { 2000, 0, { { 40, 110 }, { -50, 100 }, { 60, 20 } }, 8500, 1000, 16, { 78, -34 }, { 140, 17 }, { 0.0135f, 0.0115f },
      1800 },
    { 2000, 0, { { 60, 90 }, { -50, 100 }, { 50, 30 } }, 8500, 1000, 16, { 78, -34 }, { 140, 17 }, { 0.0135f, 0.0115f },
      1800 },
    { 1750, 0, { { 0, 130 }, { -40, 80 }, { 70, 20 } }, 10500, 1500, 16, { 78, -34 }, { 140, 17 }, { 0.0135f, 0.0115f },
      1800 },
};

struct Emitter
{
    float origin[3];
    float pitch, yaw; // degrees
    const ElemDef *defs;
};

// maps/createfx/frontend_fx.gsc
const Emitter kEmitters[] = {
    { { 223.612f, 302.933f, 0.125f }, 0, 0, kFlicker },    { { 87.5112f, 292.657f, 0.125f }, 0, 0, kFlicker },
    { { -41.6826f, 290.839f, 0.125f }, 0, 0, kFlicker },   { { -45.0426f, 441.467f, 0.125f }, 0, 0, kFlicker },
    { { 74.618f, 451.312f, 0.125f }, 0, 0, kFlicker },     { { 196.611f, 453.074f, 0.125f }, 0, 0, kFlicker },
    { { 197.121f, 574.496f, 0.125f }, 0, 0, kFlicker },    { { 70.9977f, 577.7f, 0.125f }, 0, 0, kFlicker },
    { { -54.5633f, 577.279f, 0.125f }, 0, 0, kFlicker },   { { 94.5632f, 409.003f, 123.625f }, 0, 0, kFlicker },
    { { -56.4431f, 564.975f, 144.644f }, 270, 0, kFlicker }, { { 79.1176f, 567.047f, 157.774f }, 270, 0, kFlicker },
    { { 215.095f, 593.617f, 155.785f }, 270, 0, kFlicker }, { { -50.2149f, 449.246f, 142.118f }, 270, 0, kFlicker },
    { { 85.3459f, 451.318f, 151.248f }, 270, 0, kFlicker }, { { 221.324f, 477.888f, 153.259f }, 270, 0, kFlicker },
    { { 219.564f, 264.658f, 146.773f }, 270, 0, kFlicker }, { { 83.5866f, 238.088f, 144.762f }, 270, 0, kFlicker },
    { { -51.9741f, 236.016f, 135.632f }, 270, 0, kFlicker }, { { -75.7105f, 244.176f, 0.125001f }, 0, 30, kMover },
};
constexpr int kEmitterCount = (int)(sizeof(kEmitters) / sizeof(kEmitters[0]));

// stand-in camera: across the room from the chair, looking along +y
constexpr float kCam[3] = { 85.0f, 40.0f, 80.0f };
constexpr float kHalfFovTan = 0.80f; // horizontal

struct Digit
{
    float pos[3];
    uint8_t value;
};

struct Cloud
{
    double born, dies; // ms
    float vel[3];      // units per ms
    float alpha;       // 0..1
    int fadeInMs;
    std::vector<Digit> digits;
};

struct Stream
{
    int emitter, elem;
    double next = -1;
};

std::mutex g_mx;
std::thread g_worker;
std::atomic<bool> g_loading{ false };
std::atomic<bool> g_started{ false };
int g_w = 0, g_h = 0;
std::vector<uint8_t> g_rgba;
SDL_Texture *g_tex = nullptr;

std::vector<Stream> g_streams;
std::vector<Cloud> g_clouds;
std::mt19937 g_rng(0x6e1c);
double g_lastMs = 0;

// The game's clouds blink on for 50 ms each, several times a second per spot: harsh on a screen you sit in front of.
// The launcher keeps the swarms but calms them: a flicker cloud fades in and out over ~1-1.6 s, and spawns less
// often to match, so about as many digits are lit at once without the strobing.
constexpr int kCalmIntervalMul = 22;
constexpr int kCalmLifeMs = 1000, kCalmLifeAmpMs = 600;

struct Timing
{
    int intervalMs, delayAmpMs, lifeMs, lifeAmpMs, fadeInMs;
};
Timing TimingOf(const ElemDef &d)
{
    if (d.lifeMs >= 1000) // movers already move slowly
        return { d.intervalMs, d.delayAmpMs, d.lifeMs, d.lifeAmpMs, d.fadeInMs };
    const int interval = d.intervalMs * kCalmIntervalMul;
    return { interval, interval, kCalmLifeMs, kCalmLifeAmpMs, 0 };
}

float Rand01()
{
    return (float)(g_rng() & 0xffffff) / (float)0x1000000;
}
float Pick(const Range &r)
{
    return r.base + Rand01() * r.amp;
}

void Axes(const Emitter &e, float fwd[3], float left[3], float up[3])
{
    const float p = e.pitch * 3.14159265f / 180.0f, y = e.yaw * 3.14159265f / 180.0f;
    const float sp = sinf(p), cp = cosf(p), sy = sinf(y), cy = cosf(y);
    fwd[0] = cp * cy, fwd[1] = cp * sy, fwd[2] = -sp;
    left[0] = -sy, left[1] = cy, left[2] = 0;
    up[0] = sp * cy, up[1] = sp * sy, up[2] = cp;
}

void Spawn(const Stream &s, double now)
{
    const Emitter &e = kEmitters[s.emitter];
    const ElemDef &d = e.defs[s.elem];
    float fwd[3], left[3], up[3];
    Axes(e, fwd, left, up);
    const float o0 = Pick(d.box[0]), o1 = Pick(d.box[1]), o2 = Pick(d.box[2]);
    Cloud c;
    float center[3];
    for (int k = 0; k < 3; ++k)
        center[k] = e.origin[k] + fwd[k] * o0 + left[k] * o1 + up[k] * o2;
    c.born = now;
    const Timing t = TimingOf(d);
    c.dies = now + t.lifeMs + Rand01() * t.lifeAmpMs;
    const float speed = Pick(d.speed);
    for (int k = 0; k < 3; ++k)
        c.vel[k] = fwd[k] * speed;
    c.alpha = Pick(d.alpha) / 255.0f;
    c.fadeInMs = t.fadeInMs;
    const float radius = Pick(d.radius);
    c.digits.resize(d.count);
    for (Digit &g : c.digits)
    {
        // uniform in the cloud's sphere
        float v[3], len2;
        do
        {
            for (float &a : v)
                a = Rand01() * 2.0f - 1.0f;
            len2 = v[0] * v[0] + v[1] * v[1] + v[2] * v[2];
        } while (len2 > 1.0f);
        for (int k = 0; k < 3; ++k)
            g.pos[k] = center[k] + v[k] * radius;
        g.value = (uint8_t)(g_rng() % 10);
    }
    g_clouds.push_back(std::move(c));
}

void Load(std::string gameDir)
{
    int w = 0, h = 0;
    std::vector<uint8_t> rgba;
    if (mapimage::ReadGameImage(gameDir, "fxt_misc_nixnumbers", w, h, rgba) && w >= 8 && h >= 2)
    {
        for (size_t i = 0; i + 3 < rgba.size(); i += 4)
            rgba[i + 3] = 255; // drawn additively: the black around the digits adds nothing
        std::lock_guard<std::mutex> lk(g_mx);
        g_w = w, g_h = h;
        g_rgba = std::move(rgba);
    }
    g_loading = false;
}
} // namespace

void Start(const std::string &gameDir)
{
    if (g_started.exchange(true))
        return;
    g_loading = true;
    g_worker = std::thread(Load, gameDir);
}

bool Draw(SDL_Renderer *renderer, ImDrawList *dl, const ImVec2 &min, const ImVec2 &max, float scale)
{
    if (!g_tex)
    {
        std::lock_guard<std::mutex> lk(g_mx);
        if (g_rgba.empty())
            return false;
        g_tex = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, g_w, g_h);
        if (!g_tex)
        {
            g_rgba.clear();
            return false;
        }
        SDL_UpdateTexture(g_tex, nullptr, g_rgba.data(), g_w * 4);
        SDL_SetTextureScaleMode(g_tex, SDL_SCALEMODE_LINEAR);
        SDL_SetTextureBlendMode(g_tex, SDL_BLENDMODE_ADD);
#ifndef __ANDROID__ // (Android keeps the pixels: the texture is made again for the second screen's renderer)
        g_rgba.clear();
        g_rgba.shrink_to_fit();
#endif
    }

    // step the effect
    const double now = (double)SDL_GetTicksNS() / 1e6;
    if (g_streams.empty())
    {
        for (int e = 0; e < kEmitterCount; ++e)
            for (int k = 0; k < 5; ++k)
                g_streams.push_back({ e, k });
    }
    if (now - g_lastMs > 1000.0) // first frame, or the launcher was away (game running): start fresh
    {
        g_clouds.clear();
        for (Stream &s : g_streams)
        {
            const Timing tm = TimingOf(kEmitters[s.emitter].defs[s.elem]);
            s.next = now + Rand01() * tm.delayAmpMs;
            // start with some already lit, as the room would have been running a while
            for (double t = s.next - tm.intervalMs; t > now - tm.lifeMs - tm.lifeAmpMs; t -= tm.intervalMs)
                Spawn(s, t);
        }
    }
    g_lastMs = now;
    for (Stream &s : g_streams)
    {
        const Timing tm = TimingOf(kEmitters[s.emitter].defs[s.elem]);
        while (s.next <= now)
        {
            if (s.next + tm.lifeMs + tm.lifeAmpMs > now)
                Spawn(s, s.next);
            s.next += tm.intervalMs;
        }
    }
    size_t keep = 0;
    for (size_t i = 0; i < g_clouds.size(); ++i)
        if (g_clouds[i].dies > now)
        {
            if (keep != i)
                g_clouds[keep] = std::move(g_clouds[i]);
            ++keep;
        }
    g_clouds.resize(keep);

    // draw: perspective from the stand-in camera, fitted to the area's width
    const float w = max.x - min.x, h = max.y - min.y;
    const float f = 0.5f * w / kHalfFovTan;
    const float cx = min.x + 0.5f * w, cy = min.y + 0.5f * h;
    const float cellW = 1.0f / 8.0f, cellH = 1.0f / 2.0f; // atlas: "12345678" over "90"
    // the game's digits are 1x2 units; a little larger here so they read at a launcher's size
    const float digitH = 3.6f * f, digitW = 1.8f * f;
    size_t quads = 0;
    for (const Cloud &c : g_clouds)
        quads += c.digits.size();
    (void)scale;
    quads = std::min<size_t>(quads, 15000); // one reserve stays under 16-bit indices
    if (!quads)
        return true;
    dl->PushClipRect(min, max, true);
    dl->PushTexture(ImTextureRef((ImTextureID)(intptr_t)g_tex));
    dl->PrimReserve((int)quads * 6, (int)quads * 4);
    size_t drawn = 0;
    for (const Cloud &c : g_clouds)
    {
        const float age = (float)(now - c.born);
        float a = c.alpha;
        const float left = (float)(c.dies - now);
        if (c.fadeInMs > 0)
        {
            if (age < c.fadeInMs)
                a *= age / c.fadeInMs;
            if (left < 600.0f)
                a *= left / 600.0f;
        }
        else
        {
            // calmed flicker cloud: a smooth rise and fall over its whole life
            const float u = std::clamp(age / (age + left), 0.0f, 1.0f);
            const float wave = sinf(u * 3.14159265f);
            a *= wave * wave;
        }
        if (a <= 0.01f)
            continue;
        for (const Digit &g : c.digits)
        {
            if (drawn == quads)
                break;
            const float x = g.pos[0] + c.vel[0] * age - kCam[0];
            const float depth = g.pos[1] + c.vel[1] * age - kCam[1];
            const float z = g.pos[2] + c.vel[2] * age - kCam[2];
            if (depth < 20.0f)
                continue;
            const float sx = cx + x * f / depth, sy = cy - z * f / depth;
            const float hh = 0.5f * digitH / depth, hw = 0.5f * digitW / depth;
            if (sx + hw < min.x || sx - hw > max.x || sy + hh < min.y || sy - hh > max.y)
                continue;
            const int k = (g.value + 9) % 10; // atlas order 1..9, 0
            const ImVec2 uv0((k % 8) * cellW, (k / 8) * cellH);
            const ImVec2 uv1(uv0.x + cellW, uv0.y + cellH);
            dl->PrimRectUV(ImVec2(sx - hw, sy - hh), ImVec2(sx + hw, sy + hh), uv0, uv1,
                           IM_COL32(255, 255, 255, (int)(a * 255.0f)));
            ++drawn;
        }
    }
    // give back what was reserved but not drawn (culled)
    if (drawn < quads)
        dl->PrimUnreserve((int)(quads - drawn) * 6, (int)(quads - drawn) * 4);
    dl->PopTexture();
    dl->PopClipRect();
    return true;
}

void DropTextures()
{
    if (g_tex)
        SDL_DestroyTexture(g_tex);
    g_tex = nullptr;
}

void Shutdown()
{
    if (g_worker.joinable())
        g_worker.join();
    if (g_tex)
        SDL_DestroyTexture(g_tex);
    g_tex = nullptr;
    g_clouds.clear();
}
} // namespace bo1l::numbers
