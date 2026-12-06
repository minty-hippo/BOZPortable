#pragma once
#include <portable/ptr32.h>
#include "r_rendercmds.h"
#include "rb_state.h"

struct SpotShadowMapCallbackUserData
{
    Ptr32<const GfxSpotShadow> shadow;
    Ptr32<const GfxDrawSurfListInfo> drawList;
};

void __cdecl R_DrawSpotShadowMapCallback(const void *userData, GfxCmdBufContext context, GfxCmdBufContext prepassContext);
void __cdecl RB_SpotShadowMaps(const GfxBackEndData *data, const GfxViewInfo *viewInfo);
void    R_DrawSpotShadowMapArray(const GfxViewInfo *viewInfo, GfxCmdBuf *cmdBuf);
void __cdecl RB_DrawSpotShadowOverlay();
void __cdecl RB_SetSpotShadowOverlayScaleAndBias(const GfxSpotShadow *spotShadow);

static const float shadowmapClearColor[4] = { 1.0, 1.0, 1.0, 1.0 };