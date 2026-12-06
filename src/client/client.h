#pragma once
#include <portable/local_clients.h>
#include "cl_main.h"
#include <client_mp/cl_main_mp.h>


inline connstate_t __cdecl CL_GetLocalClientConnectionState(int localClientNum)
{
    iassert((unsigned)localClientNum < MAX_LOCAL_CLIENTS); // BOZportable splitscreen
    return clientUIActives[localClientNum].connectionState;
}

extern clientActive_t *clients;
inline clientActive_t *__cdecl CL_GetLocalClientGlobals(int localClientNum)
{
    ///iassert(clients); // WOW! WEIRD
    iassert((unsigned)localClientNum < MAX_LOCAL_CLIENTS); // BOZportable splitscreen

    return &clients[localClientNum];
}