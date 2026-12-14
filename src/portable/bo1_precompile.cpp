// BOZportable shader precompile (the launcher's first-run step; separate from the in-game shader warming option).
//
// The launcher starts the game once per installed map with '+set bo1_precompile <progress file>' and
// '+set r_shaderWarming 1'. The level loads, the render thread draws every pass of every loaded material once (the
// shader warming draw, RB_ShaderWarming), which makes the graphics driver (D3D9, DXVK / Vulkan, MoltenVK / Metal)
// compile and keep those shaders in its own on-disk cache. Then the game quits. The launcher shows the progress from
// the file: one line, "<stage> <fraction>", stage loading / warming / done.
#include <portable/bo1_diag.h>
#include <qcommon/common.h>
#include <client/client.h>
#include <gfx_d3d/r_init.h>
#include <database/db_file_load.h>
#include <win32/win_shared.h>
#include <cstdio>
#include <cstdlib>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

bool BO1_Precompiling()
{
    static const dvar_s *path;
    if ( !path )
        path = Dvar_FindVar("bo1_precompile");
    return path && path->type == DVAR_TYPE_STRING && path->current.string && path->current.string[0];
}

static void BO1_Precompile_Write(const char *stage, float fraction)
{
    const dvar_s *path = Dvar_FindVar("bo1_precompile");
    if ( !path || !path->current.string || !path->current.string[0] )
        return;
    FILE *f = fopen(path->current.string, "w");
    if ( !f )
        return;
    fprintf(f, "%s %.3f\n", stage, fraction);
    fclose(f);
}

// once a frame (SCR_DrawScreenField)
void BO1_Precompile_Frame()
{
    if ( !BO1_Precompiling() )
        return;
    static int s_lastWrite;
    static int s_activeSince;
    static int s_doneFrames;
    static bool s_sawWarm;
    const int now = static_cast<int>(Sys_Milliseconds());
    const bool active = CL_GetLocalClientConnectionState(0) == CA_ACTIVE && rgp.world;
    const char *stage = "loading";
    float fraction = static_cast<float>(DB_GetLoadedFraction());
    if ( active )
    {
        if ( !s_activeSince )
            s_activeSince = now;
        if ( rgp.needMaterialPreload )
        {
            s_sawWarm = true;
            s_doneFrames = 0;
            stage = "warming";
            extern int g_bo1WarmNext, g_bo1WarmTotal; // rb_draw3d.cpp: the warm runs over many frames
            fraction = g_bo1WarmTotal > 0 ? 0.9f * static_cast<float>(g_bo1WarmNext) / static_cast<float>(g_bo1WarmTotal) : 0.5f;
        }
        else if ( s_sawWarm || now - s_activeSince > 5000 )
        {
            // the warm pass ran (or the level never asked for one): a few more frames, then quit
            stage = "warming";
            fraction = 0.9f;
            if ( ++s_doneFrames >= 30 )
            {
                BO1_Precompile_Write("done", 1.0f);
                Com_Printf(16, "precompile: shaders for this level are compiled, quitting\n");
                fflush(nullptr);
#ifdef _WIN32
                TerminateProcess(GetCurrentProcess(), 0);
#else
                _exit(0);
#endif
            }
        }
    }
    if ( now - s_lastWrite >= 250 )
    {
        s_lastWrite = now;
        BO1_Precompile_Write(stage, fraction);
    }
}
