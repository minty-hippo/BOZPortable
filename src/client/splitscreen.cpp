#include <sound/snd_public_async.h>
#include <portable/local_clients.h>
#include "splitscreen.h"
#include <universal/assertive.h>
#include <ui/ui_main.h>
#include <qcommon/com_clients.h>
#include "cl_main.h"

// BOZportable splitscreen: which local players are in the game. Local player 0 always is; players 1-3 join through
// CL_LocalClient_SetActive (splitscreen join). Retail PC was built for one local player and returned 1 / true here.
static unsigned int s_activeLocalClients = 1u;

void __cdecl CL_LocalClient_SetActive(int localClientNum, bool active)
{
    if ( localClientNum <= 0 || localClientNum >= MAX_LOCAL_CLIENTS )
        return;
    if ( active )
        s_activeLocalClients |= 1u << localClientNum;
    else
    {
        if ( s_activeLocalClients & (1u << localClientNum) )
            SND_DisconnectListener(localClientNum); // a player who leaves no longer hears the world
        s_activeLocalClients &= ~(1u << localClientNum);
    }
}

int __cdecl CL_LocalClient_GetActiveCount()
{
    int count = 0;
    for ( int i = 0; i < MAX_LOCAL_CLIENTS; ++i )
        count += (s_activeLocalClients >> i) & 1;
    return count;
}

char __cdecl CL_LocalClient_IsActive(int localClientNum)
{
    if ( localClientNum < 0 || localClientNum >= MAX_LOCAL_CLIENTS )
        return 0;
    return (s_activeLocalClients >> localClientNum) & 1;
}

char __cdecl CL_LocalClient_IsFirstActive(int localClientNum)
{
    for ( int i = 0; i < MAX_LOCAL_CLIENTS; ++i )
        if ( (s_activeLocalClients >> i) & 1 )
            return i == localClientNum;
    return 0;
}

char __cdecl CL_AllLocalClientsDisconnected()
{
    int client; // [esp+0h] [ebp-4h]

    if ( UI_IsFullscreen(0) )
        return 1;
    for ( client = 0; client < MAX_LOCAL_CLIENTS; ++client )
    {
        if (CL_LocalClient_IsActive(client) && clientUIActives[client].connectionState >= CA_CONNECTING)
            return 0;
    }
    return 1;
}

char __cdecl CL_AnyLocalClientStateActive()
{
    int localClientNum; // [esp+0h] [ebp-4h]

    for ( localClientNum = 0; localClientNum < MAX_LOCAL_CLIENTS; ++localClientNum )
    {
        if (CL_LocalClient_IsActive(localClientNum) && clientUIActives[localClientNum].connectionState == CA_ACTIVE)
            return 1;
    }
    return 0;
}

char __cdecl CL_AnyLocalClientChallenging()
{
    int localClientNum; // [esp+0h] [ebp-4h]

    for ( localClientNum = 0; localClientNum < MAX_LOCAL_CLIENTS; ++localClientNum )
    {
        if (CL_LocalClient_IsActive(localClientNum) && clientUIActives[localClientNum].connectionState == CA_CHALLENGING)
            return 1;
    }
    return 0;
}

void __cdecl CL_LocalClients_SetAllUsedActive()
{
    int localClientNum; // [esp+0h] [ebp-4h]

    for ( localClientNum = 0; localClientNum < MAX_LOCAL_CLIENTS; ++localClientNum )
    {
        Com_LocalClient_IsBeingUsed(localClientNum);
        //BLOPS_NULLSUB();
    }
}

int __cdecl CL_LocalActiveIndexFromClientNum(int localClientNum)
{
    int index = 0;
    for ( int i = 0; i < localClientNum && i < MAX_LOCAL_CLIENTS; ++i )
        index += (s_activeLocalClients >> i) & 1;
    return index;
}

extern const dvar_t *name; // BO1TODO: remove this extern hack after live/ folder done
const char *__cdecl CL_ControllerIndex_GetUsername()
{
    return name->current.string;
}

