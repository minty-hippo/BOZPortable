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

#include <vector>

cg_s *__cdecl CG_GetLocalClientGlobals(int localClientNum);

void CG_VrHud_Draw(int lc)
{
    if (bo1vr::StereoMode() != 1)
        return;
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
