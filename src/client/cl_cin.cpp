#include "cl_cin.h"
#include <gfx_d3d/r_cinematic.h>
#include <gfx_d3d/r_init.h>
#include <gfx_d3d/r_rendercmds.h>
#include <universal/dvar.h>
#include <universal/q_shared.h>
#include <server_mp/sv_init_mp.h>
#include "client.h"
#include <client_mp/cl_cgame_mp.h>
#include <qcommon/cmd.h>
#include <win32/win_main.h>
#include <string.h>

bool cin_skippable = true;

void __cdecl SCR_DrawCinematicFrame()
{
    if ( rgp.cinematicMaterial && R_Cinematic_IsStarted() && !R_Cinematic_IsFinished() )
    {
        float w = (float)(cls.vidConfig.displayWidth > 0 ? cls.vidConfig.displayWidth : 640);
        float h = (float)(cls.vidConfig.displayHeight > 0 ? cls.vidConfig.displayHeight : 480);
        R_AddCmdDrawStretchPic(0.0f, 0.0f, w, h, 0.0f, 0.0f, 1.0f, 1.0f, 0, rgp.cinematicMaterial);
    }
}

void __cdecl CL_StartMapLoadingCinematic(const char *mapname)
{
    char bikName[128];
    char path[256];
    const char *cwd;
    char curName[64];
    unsigned int curTime = 0;

    if ( Sys_IsHeadless() || !mapname || !*mapname )
        return;

    Com_sprintf(bikName, sizeof(bikName), "%s_load", mapname);
    if ( R_Cinematic_IsStarted() && !R_Cinematic_IsFinished()
        && R_Cinematic_GetFilenameAndTimeInMsec(curName, sizeof(curName), &curTime)
        && !I_stricmp(curName, bikName) )
    {
        return;
    }

    cwd = Sys_Cwd();
    if ( !cwd )
        return;

    Com_sprintf(path, sizeof(path), "%s\\main\\video\\%s.bik", cwd, bikName);
    if ( GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES )
    {
        Com_sprintf(path, sizeof(path), "%s\\raw\\video\\%s.bik", cwd, bikName);
        if ( GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES )
            return;
    }

    R_Cinematic_StartPlayback_SP(bikName, 0, 0.0f);
}

void __cdecl CL_StopMapLoadingCinematic()
{
    char curName[64];
    unsigned int curTime = 0;
    size_t len;

    if ( !R_Cinematic_IsStarted() )
        return;
    if ( !R_Cinematic_GetFilenameAndTimeInMsec(curName, sizeof(curName), &curTime) )
        return;
    len = strlen(curName);
    if ( len >= 5 && !I_stricmp(curName + len - 5, "_load") )
        R_Cinematic_StopPlayback();
}

void __cdecl SCR_DrawCinematic()
{
    if ( R_Cinematic_IsNextReady() )
        R_Cinematic_StartNextPlayback();
    if ( R_Cinematic_IsFinished() )
    {
        if ( Dvar_GetBool("com_movieIsPlaying") )
            Dvar_SetBool((dvar_s *)com_movieIsPlaying, 0);
        SCR_StopCinematic();
    }
    if ( R_Cinematic_IsStarted() && !Dvar_GetBool("com_movieIsPlaying") )
        Dvar_SetBool((dvar_s *)com_movieIsPlaying, 1);
    SCR_DrawCinematicFrame();
}

void __cdecl SCR_StopCinematic()
{
    const char *v0; // eax
    int clientNum; // [esp+0h] [ebp-8h]
    bool oneClientWasChanged; // [esp+7h] [ebp-1h]

    if ( cin_skippable || R_Cinematic_IsFinished() )
    {
        R_Cinematic_StopPlayback();
        oneClientWasChanged = 0;
        for ( clientNum = 0; clientNum < 1; ++clientNum )
        {
            if ( CL_GetLocalClientConnectionState(clientNum) == 1 || CL_GetLocalClientConnectionState(clientNum) == 2 )
            {
                oneClientWasChanged = 1;
                CL_SetLocalClientConnectionState(clientNum, CA_DISCONNECTED);
            }
        }
        if ( oneClientWasChanged && *(_BYTE *)nextmap->current.string )
        {
            v0 = va("%s\n", +(nextmap->current.string));
            Cbuf_AddText(0, v0);
            Dvar_SetString((dvar_s *)nextmap, "");
        }
    }
}

