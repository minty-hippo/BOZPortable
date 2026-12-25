// BOZportable VR: each gun held, its name and rounds (and its state: open, no magazine, to be racked), drawn above it
// in each eye's half of the view (vr_preview's side by side; vr/bo1_vr_game.cpp gives the labels)
#include "cg_local_mp.h"
#include "cg_main_mp.h"
#include <cgame/cg_local.h>
#include <client/screen_placement.h>
#include <ui/ui_main.h>
#include <ui/ui_atoms.h>
#include <gfx_d3d/r_material.h>
#include <vr/bo1_vr.h>
#include <cgame_mp/cg_newDraw_mp.h>
#include <cgame/cg_drawtools.h>

#include <algorithm>
#include <cmath>
#include <vector>

cg_s *__cdecl CG_GetLocalClientGlobals(int localClientNum);

namespace
{
// a point on an eye's half, in the HUD's units from the screen's centre (480 high); false off the eye's view
bool EyePoint(const cg_s *cg, int eye, const float world[3], float &x, float &y, float margin = 0.0f)
{
    float u, v;
    if (!bo1vr::ProjectForEye(&cg->refdef, eye, world, u, v))
        return false;
    if (u < margin || u > 1.0f - margin || v < margin || v > 1.0f - margin)
        return false;
    const float aspect = cg->refdef.height > 0 ? (float)cg->refdef.width / (float)cg->refdef.height : 16.0f / 9.0f;
    x = (eye * 0.5f + u * 0.5f - 0.5f) * 480.0f * aspect;
    y = (v - 0.5f) * 480.0f;
    return true;
}

// a crosshair where each gun points, at the depth of what it points at
void DrawCrosshairs(int lc, const cg_s *cg, const ScreenPlacement *sp, Material *white)
{
    static std::vector<bo1vr::AimPoint> s_aims;
    bo1vr::AimPoints(lc, s_aims);
    for (const bo1vr::AimPoint &a : s_aims)
        for (int eye = 0; eye < 2; ++eye)
        {
            float x, y;
            if (!EyePoint(cg, eye, a.pos, x, y, 0.02f))
                continue;
            const float c[4] = { 1.0f, 1.0f, 1.0f, a.ready ? 0.85f : 0.35f };
            const float sh[4] = { 0.0f, 0.0f, 0.0f, a.ready ? 0.5f : 0.2f };
            const float g = 2.0f, l = 4.0f, t = 1.0f; // gap, tick length, thickness
            for (int pass = 0; pass < 2; ++pass)
            {
                const float o = pass ? 0.0f : 0.6f; // a dark outline under the white
                const float *col = pass ? c : sh;
                const float tt = t + (pass ? 0.0f : 1.2f);
                UI_DrawHandlePic(sp, x - g - l - o, y - tt * 0.5f, l + o, tt, 2, 2, col, white);
                UI_DrawHandlePic(sp, x + g, y - tt * 0.5f, l + o, tt, 2, 2, col, white);
                UI_DrawHandlePic(sp, x - tt * 0.5f, y - g - l - o, tt, l + o, 2, 2, col, white);
                UI_DrawHandlePic(sp, x - tt * 0.5f, y + g, tt, l + o, 2, 2, col, white);
            }
        }
}

// the left forearm raised: the player's health and points on it, like a watch
void DrawForearm(int lc, const cg_s *cg, const ScreenPlacement *sp, Material *white)
{
    float pos[3], right[3], up[3];
    if (!bo1vr::ForearmPanel(lc, pos, right, up))
        return;
    const playerState_s *ps = &cg->predictedPlayerState;
    const float health = ps->stats[2] > 0 ? (float)ps->stats[0] / (float)ps->stats[2] : 0.0f;
    const int points = cg->clientNum >= 0 && cg->clientNum < 32 ? cg->bgs.clientinfo[cg->clientNum].score.score : 0;
    char pts[32];
    snprintf(pts, sizeof(pts), "%d", points);
    static int s_n;
    if (++s_n % 120 == 1)
        Com_Printf(8, "[vr] forearm: health %.0f%%, %s points (at %.0f %.0f %.0f)\n", health * 100.0f, pts, pos[0], pos[1],
                   pos[2]);
    for (int eye = 0; eye < 2; ++eye)
    {
        // its size on the eye: the panel's 1 in axis, projected
        float x, y, x2, y2;
        const float r2[3] = { pos[0] + right[0], pos[1] + right[1], pos[2] + right[2] };
        if (!EyePoint(cg, eye, pos, x, y) || !EyePoint(cg, eye, r2, x2, y2))
            continue;
        const float inch = std::max(4.0f, std::min(60.0f, sqrtf((x2 - x) * (x2 - x) + (y2 - y) * (y2 - y))));
        const float w = inch * 2.4f, h = inch * 1.3f;
        {
            // inside its own eye's half (the preview's two halves side by side)
            const float aspect = cg->refdef.height > 0 ? (float)cg->refdef.width / (float)cg->refdef.height : 16.0f / 9.0f;
            const float half = 480.0f * aspect * 0.5f, lo = eye ? 0.0f : -half, hi = eye ? half : 0.0f;
            x = std::max(lo + w * 0.5f + 2.0f, std::min(hi - w * 0.5f - 2.0f, x));
        }
        static const float kBack[4] = { 0.02f, 0.02f, 0.02f, 0.7f };
        UI_DrawHandlePic(sp, x - w * 0.5f, y - h * 0.5f, w, h, 2, 2, kBack, white);
        // points
        const float scale = std::max(0.12f, std::min(0.6f, inch * 0.022f));
        Font_s *font = UI_GetFontHandle(sp, 0, scale);
        static const float kPts[4] = { 1.0f, 0.86f, 0.35f, 1.0f };
        const float tw = (float)UI_TextWidth(pts, 0, font, scale);
        UI_DrawText(sp, pts, 0x7FFFFFFF, font, x - tw * 0.5f, y - h * 0.08f, 2, 2, scale, kPts, 3);
        // health: a bar under it, green to red
        const float bw = w * 0.8f, bh = std::max(1.5f, h * 0.14f), bx = x - bw * 0.5f, by = y + h * 0.18f;
        static const float kTrough[4] = { 0.2f, 0.2f, 0.2f, 0.9f };
        UI_DrawHandlePic(sp, bx, by, bw, bh, 2, 2, kTrough, white);
        const float hp = std::max(0.0f, std::min(1.0f, health));
        const float col[4] = { hp < 0.5f ? 1.0f : 2.0f - hp * 2.0f, hp > 0.5f ? 1.0f : hp * 2.0f, 0.15f, 1.0f };
        UI_DrawHandlePic(sp, bx, by, bw * hp, bh, 2, 2, col, white);
    }
}

// the game's use hint ("Press F to buy ...") in each eye, a little under the middle (its menu isn't drawn)
void DrawUseHint(int lc, const cg_s *cg, const ScreenPlacement *sp)
{
    if (cg->cursorHintIcon != 1 && cg->cursorHintIcon != 2)
        return;
    if (cg->cursorHintString < 0)
        return;
    const char *text = CG_GetUseString(lc);
    if (!text || !*text)
        return;
    const float alpha = (float)CG_FadeAlpha(cg->time, cg->cursorHintTime, cg->cursorHintFade, 100);
    if (alpha <= 0.0f)
        return;
    const float scale = 0.26f;
    Font_s *font = UI_GetFontHandle(sp, 0, scale);
    const float col[4] = { 1.0f, 1.0f, 1.0f, alpha };
    const float tw = (float)UI_TextWidth(text, 0, font, scale);
    const float aspect = cg->refdef.height > 0 ? (float)cg->refdef.width / (float)cg->refdef.height : 16.0f / 9.0f;
    for (int eye = 0; eye < 2; ++eye)
    {
        const float cx = (eye * 0.5f + 0.25f - 0.5f) * 480.0f * aspect;
        UI_DrawText(sp, (char *)text, 0x7FFFFFFF, font, cx - tw * 0.5f, 70.0f, 2, 2, scale, col, 3);
    }
}
} // namespace

void CG_VrHud_Draw(int lc)
{
    if (bo1vr::StereoMode() != 1)
        return;
    if (bo1vr::DiegeticHud())
    {
        const ScreenPlacement *sp = &scrPlaceView[lc];
        Material *white = Material_RegisterHandle("white", 7);
        const cg_s *cg = CG_GetLocalClientGlobals(lc);
        DrawCrosshairs(lc, cg, sp, white);
        DrawForearm(lc, cg, sp, white);
        DrawUseHint(lc, cg, sp);
    }
    static std::vector<bo1vr::HudLabel> s_labels;
    bo1vr::HudLabels(lc, s_labels);
    static int s_n;
    const bool log = (++s_n % 300) == 1;
    if (log)
        Com_Printf(8, "[vr] hud: %d labels\n", (int)s_labels.size());
    if (s_labels.empty())
        return;
    const ScreenPlacement *sp = &scrPlaceView[lc];
    Material *white = Material_RegisterHandle("white", 7);
    const cg_s *cg = CG_GetLocalClientGlobals(lc);
    const float scaleName = 0.22f, scaleAmmo = 0.30f;
    Font_s *fName = UI_GetFontHandle(sp, 0, scaleName), *fAmmo = UI_GetFontHandle(sp, 0, scaleAmmo);
    static const float kBack[4] = { 0.0f, 0.0f, 0.0f, 0.55f };
    static const float kName[4] = { 0.85f, 0.85f, 0.85f, 1.0f };
    static const float kAmmo[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    static const float kLow[4] = { 1.0f, 0.35f, 0.25f, 1.0f };
    for (const bo1vr::HudLabel &l : s_labels)
        for (int eye = 0; eye < 2; ++eye)
        {
            float u = -1.0f, v = -1.0f;
            const bool on = bo1vr::ProjectForEye(&cg->refdef, eye, l.pos, u, v);
            if (log)
                Com_Printf(8, "[vr] hud: %s %s eye %d at %.2f %.2f%s (pos %.0f %.0f %.0f, view %.0f %.0f %.0f)\n", l.name,
                           l.ammo, eye, u, v, on ? "" : " (off)", l.pos[0], l.pos[1], l.pos[2], cg->refdef.vieworg[0],
                           cg->refdef.vieworg[1], cg->refdef.vieworg[2]);
            if (!on)
                continue;
            // a gun just out of view (held low, as at rest): its label kept at the edge nearest it, dimmed
            const bool pinned = u < 0.08f || u > 0.92f || v < 0.08f || v > 0.9f;
            u = u < 0.08f ? 0.08f : u > 0.92f ? 0.92f : u;
            v = v < 0.08f ? 0.08f : v > 0.9f ? 0.9f : v;
            // the eye's half of the screen, in the HUD's units from its centre (480 high, as wide as the screen's shape)
            const float aspect = cg->refdef.height > 0 ? (float)cg->refdef.width / (float)cg->refdef.height : 16.0f / 9.0f;
            const float wn = (float)UI_TextWidth(l.name, 0, fName, scaleName);
            const float wa = (float)UI_TextWidth(l.ammo, 0, fAmmo, scaleAmmo);
            const float w = (wn > wa ? wn : wa) + 8.0f;
            // the whole box inside its own eye's half
            const float eyeW = 480.0f * aspect * 0.5f, m = (w * 0.5f + 2.0f) / eyeW;
            u = u < m ? m : u > 1.0f - m ? 1.0f - m : u;
            const float cx = (eye * 0.5f + u * 0.5f - 0.5f) * 480.0f * aspect, cy = (v - 0.5f) * 480.0f;
            const float back[4] = { kBack[0], kBack[1], kBack[2], pinned ? kBack[3] * 0.6f : kBack[3] };
            UI_DrawHandlePic(sp, cx - w * 0.5f, cy - 26.0f, w, 28.0f, 2, 2, back, white);
            UI_DrawText(sp, (char *)l.name, 0x7FFFFFFF, fName, cx - wn * 0.5f, cy - 15.0f, 2, 2, scaleName, kName, 3);
            UI_DrawText(sp, (char *)l.ammo, 0x7FFFFFFF, fAmmo, cx - wa * 0.5f, cy - 1.0f, 2, 2, scaleAmmo,
                        l.low ? kLow : kAmmo, 3);
        }
}
