#pragma once
#include "r_dpvs.h"

struct GfxSceneEntity;

struct DpvsEntityCmd;
void __cdecl R_AddEntitySurfacesInFrustumCmd(DpvsEntityCmd *cmd);
bool __cdecl R_BoundsInCell(mnode_t *node, int findCellIndex, const float *mins, const float *maxs);
bool __cdecl R_BoundsInCell_r(mnode_t *node, int findCellIndex, const float *mins, const float *maxs);
void __cdecl R_ForceAddEntitySurfacesInFrustumCmd(GfxSceneEntity *sceneEnt, unsigned __int8 *entVisData);
