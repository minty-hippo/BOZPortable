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
#include <cstring>
#include <mutex>
#include <string>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif
#ifdef __APPLE__
#include <dlfcn.h>
#include <metal/mtl_d3d9.h>
#endif

namespace
{
std::mutex s_progMx;
int s_lastProgWrite = 0;
int s_warmDone = 0;
int s_warmTotal = 0;
} // namespace

bool BO1_Precompiling()
{
    static const dvar_s *path;
    if ( !path )
        path = Dvar_FindVar("bo1_precompile");
    return path && path->type == DVAR_TYPE_STRING && path->current.string && path->current.string[0];
}

static void BO1_Precompile_Write(const char *stage, float fraction, int done, int total)
{
    const dvar_s *path = Dvar_FindVar("bo1_precompile");
    if ( !path || !path->current.string || !path->current.string[0] )
        return;
    std::lock_guard<std::mutex> lk(s_progMx);
    const std::string dst = static_cast<const char *>(path->current.string);
    const std::string tmp = dst + ".tmp";
    FILE *f = fopen(tmp.c_str(), "w");
    if ( !f )
        return;
    fprintf(f, "%s %.4f %d %d\n", stage, fraction, done, total);
    fclose(f);
#ifdef _WIN32
    MoveFileExA(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING);
#else
    rename(tmp.c_str(), dst.c_str());
#endif
}

void BO1_Precompile_SetShaderProgress(int done, int total)
{
    if ( !BO1_Precompiling() )
        return;
    s_warmDone = done;
    s_warmTotal = total;
    const int now = static_cast<int>(Sys_Milliseconds());
    if ( done > 0 && done < total && now - s_lastProgWrite < 120 )
        return;
    s_lastProgWrite = now;
    const float frac = total > 0 ? static_cast<float>(done) / static_cast<float>(total) : 0.0f;
    BO1_Precompile_Write("warming", frac, done, total);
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
    int done = 0;
    int total = 0;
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
            done = s_warmDone;
            total = s_warmTotal > 0 ? s_warmTotal : g_bo1WarmTotal;
#ifdef __APPLE__
            if ( !BO1Metal_Wanted() )
            {
                static int (*dxvkStatusFn)(unsigned int *, unsigned int *) =
                    reinterpret_cast<int (*)(unsigned int *, unsigned int *)>(dlsym(RTLD_DEFAULT, "BO1Dxvk_GetWarmStatus"));
                unsigned int dxDone = 0, dxTotal = 0;
                if ( dxvkStatusFn && dxvkStatusFn(&dxDone, &dxTotal) && dxTotal > 0 )
                {
                    done = static_cast<int>(dxDone);
                    total = static_cast<int>(dxTotal);
                }
            }
            else
#endif
            {
                done = s_warmDone > g_bo1WarmNext ? s_warmDone : g_bo1WarmNext;
                total = s_warmTotal > g_bo1WarmTotal ? s_warmTotal : g_bo1WarmTotal;
            }
            fraction = total > 0 ? static_cast<float>(done) / static_cast<float>(total) : 0.0f;
        }
        else if ( s_sawWarm || now - s_activeSince > 5000 )
        {
#ifdef __APPLE__
            static int (*dxvkStatusFn)(unsigned int *, unsigned int *) =
                reinterpret_cast<int (*)(unsigned int *, unsigned int *)>(dlsym(RTLD_DEFAULT, "BO1Dxvk_GetWarmStatus"));
            static int s_dxvkDrainFrames = 0;
            static int s_dxvkFinalTotal = 0;
            if ( !BO1Metal_Wanted() && dxvkStatusFn )
            {
                unsigned int dxDone = 0, dxTotal = 0;
                const int activeWorkers = dxvkStatusFn(&dxDone, &dxTotal);
                ++s_dxvkDrainFrames;
                if ( dxTotal > 0 )
                    s_dxvkFinalTotal = static_cast<int>(dxTotal);
                if ( s_dxvkDrainFrames < 6 || (activeWorkers && dxTotal > 0 && dxDone < dxTotal) )
                {
                    s_doneFrames = 0;
                    stage = "warming";
                    done = static_cast<int>(dxDone);
                    total = static_cast<int>(dxTotal);
                    fraction = dxTotal > 0 ? static_cast<float>(dxDone) / static_cast<float>(dxTotal) : 0.0f;
                    if ( now - s_lastWrite >= 200 )
                    {
                        s_lastWrite = now;
                        BO1_Precompile_Write(stage, fraction, done, total);
                    }
                    // Yield CPU/GPU between frames while worker threads compile in parallel
                    usleep(30000);
                    return;
                }
            }
#endif
            // the warm pass ran (or the level never asked for one): a few more frames, then quit
            stage = "warming";
#ifdef __APPLE__
            const int finalTot = s_dxvkFinalTotal > 0 ? s_dxvkFinalTotal : s_warmTotal;
#else
            const int finalTot = s_warmTotal;
#endif
            done = finalTot;
            total = finalTot;
            fraction = 1.0f;
            if ( ++s_doneFrames >= 30 )
            {
#ifdef __APPLE__
                if ( BO1Metal_Wanted() )
                    BO1Metal_FlushPipelineCache();
#endif
                BO1_Precompile_Write("done", 1.0f, total, total);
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
    if ( now - s_lastWrite >= 200 )
    {
        s_lastWrite = now;
        BO1_Precompile_Write(stage, fraction, done, total);
    }
}
