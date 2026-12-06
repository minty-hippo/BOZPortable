#include <portable/local_clients.h>
#pragma once
#include <portable/ptr32.h>
#include <xanim/dobj.h>
#include <xanim/xanim.h>

#include <cgame/cg_weapons.h>

struct ViewModelHand // sizeof=0x8
{                                       // XREF: ViewModelInfo/r
    int iPrevAnim;
    int iHandAnimIndex;
};

struct ViewModelInfo // sizeof=0x34
{
    Ptr32<DObj> viewModelDObj;
    int hasAnimTree;
    Ptr32<struct XAnimTree_s> tree;
    Ptr32<XAnim_s> anims;
    unsigned int partBits[5];
    ViewModelHand hand[2];
};

extern ViewModelInfo *cg_viewModelArray;
extern weaponInfo_s *cg_weaponsArray[MAX_LOCAL_CLIENTS];

inline ViewModelInfo *__cdecl CG_GetLocalClientViewModelInfo(int localClientNum)
{
    iassert((unsigned)localClientNum < MAX_LOCAL_CLIENTS); // BOZportable splitscreen

    return &cg_viewModelArray[localClientNum];
}


inline weaponInfo_s *__cdecl CG_GetLocalClientWeaponInfo(int localClientNum, int weaponIndex)
{
    iassert((unsigned)localClientNum < MAX_LOCAL_CLIENTS); // BOZportable splitscreen

    return &cg_weaponsArray[localClientNum][weaponIndex];
}
