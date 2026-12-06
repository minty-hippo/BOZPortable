#include "mem_firstfit.h"
#include "assertive.h"
#include <win32/win_common.h>

HunkUser *__cdecl Hunk_FirstFitInit(
                unsigned int *buffer,
                unsigned int size,
                HU_ALLOCATION_SCHEME scheme,
                unsigned int flags,
                void *scheme_specific_data,
                const char *name,
                int type)
{
    if ( (flags & 2) == 0
        && !Assert_MyHandler(
                    "C:\\projects_pc\\cod\\codsrc\\src\\universal\\mem_firstfit.cpp",
                    49,
                    0,
                    "%s",
                    "(flags & HF_FROMBUFFER)!=0") )
    {
        __debugbreak();
    }
    if ( size <= 0x28
        && !Assert_MyHandler(
                    "C:\\projects_pc\\cod\\codsrc\\src\\universal\\mem_firstfit.cpp",
                    50,
                    0,
                    "%s",
                    "size>sizeof(FIRSTFIT_HUNKUSER)+sizeof(FIRSTFIT_HEAPNODE)") )
    {
        __debugbreak();
    }
    HunkUser *u = (HunkUser *)buffer;
    u->scheme = scheme;
    u->flags = flags;
    u->name = name;
    u->type = type;
    u[1].scheme = (HU_ALLOCATION_SCHEME)size;
    u[1].flags = PTR32_ENCODE(u + 2);
    *(_firstfit_heapnode **)(u + 2) = nullptr;
    ((_firstfit_heapnode *)(u + 2))->size = (int)(size - sizeof(HunkUser) * 2);
    u[1].name = (const char *)(intptr_t)-1;
    u[1].type = (int)(sizeof(HunkUser) * 2);
    return u;
}

void __cdecl Hunk_FirstFitReset(HunkUser *_user)
{
    _user[1].flags = PTR32_ENCODE(&_user[2]);
    _firstfit_heapnode *node = (_firstfit_heapnode *)PTR32_DECODE(_user[1].flags);
    node->next = nullptr;
    node->size = _user[1].scheme - (int)(sizeof(HunkUser) * 2);
    _user[1].type = (int)(sizeof(HunkUser) * 2);
}

void __cdecl Hunk_FirstFitDestroy(HunkUser *_user)
{
    _user->scheme = HU_SCHEME_DEFAULT;
    _user->flags = 0;
    _user->name = 0;
    _user->type = 0;
    _user[1].scheme = HU_SCHEME_DEFAULT;
    _user[1].flags = 0;
    _user[1].name = 0;
    _user[1].type = 0;
}

void *__cdecl Hunk_FirstFitAlloc(HunkUser *_user, int size, int alignment)
{
    _firstfit_heapnode *free_link; // [esp+10h] [ebp-20h]
    int adj_size; // [esp+18h] [ebp-18h]
    uintptr_t userAddr;
    _firstfit_heapnode *last; // [esp+2Ch] [ebp-4h]

    if ( alignment <= 0
        && !Assert_MyHandler("C:\\projects_pc\\cod\\codsrc\\src\\universal\\mem_firstfit.cpp", 90, 0, "%s", "alignment>0") )
    {
        __debugbreak();
    }
    Sys_EnterCriticalSection(CRITSECT_MEMFIRSTFIT);
    free_link = (_firstfit_heapnode *)PTR32_DECODE(_user[1].flags);
    last = 0;
    while ( 1 )
    {
        if ( !free_link )
            goto LABEL_16;
        userAddr = ~(uintptr_t)(alignment - 1) & ((uintptr_t)free_link + alignment + sizeof(_firstfit_heapnode) + sizeof(void *) - 1);
        adj_size = (int)(userAddr - (uintptr_t)free_link) + size;
        if ( free_link->size >= adj_size )
            break;
        last = free_link;
        free_link = free_link->next;
    }
    if ( !free_link->next && (int)(free_link->size - adj_size) <= 1024 )
    {
LABEL_16:
        Sys_LeaveCriticalSection(CRITSECT_MEMFIRSTFIT);
        return nullptr;
    }
    if ( (int)(free_link->size - adj_size) > 1024 )
    {
        _firstfit_heapnode *new_node = (_firstfit_heapnode *)(userAddr + size);
        new_node->next = free_link->next;
        new_node->size = free_link->size - adj_size;
        free_link->next = new_node;
        free_link->size = adj_size;
    }
    if ( last )
        last->next = free_link->next;
    else
        _user[1].flags = PTR32_ENCODE(free_link->next);
    free_link->next = (_firstfit_heapnode *)(intptr_t)-559038737;
    *((_firstfit_heapnode **)userAddr - 1) = free_link;
    _user[1].type += free_link->size;
    Sys_LeaveCriticalSection(CRITSECT_MEMFIRSTFIT);
    return (void *)userAddr;
}

void __cdecl Hunk_FirstFitFree(HunkUser *_user, void *ptr)
{
    _firstfit_heapnode *free_link; // [esp+0h] [ebp-14h]
    _firstfit_heapnode *scan; // [esp+8h] [ebp-Ch]
    _firstfit_heapnode *last; // [esp+10h] [ebp-4h]

    if ( ptr )
    {
        Sys_EnterCriticalSection(CRITSECT_MEMFIRSTFIT);
        last = 0;
        scan = (_firstfit_heapnode *)PTR32_DECODE(_user[1].flags);
        free_link = *((_firstfit_heapnode **)ptr - 1);
        if ( free_link->next == (_firstfit_heapnode *)(intptr_t)-559038737 )
        {
            _user[1].type -= free_link->size;
            if ( !_user[1].flags
                && !Assert_MyHandler(
                            "C:\\projects_pc\\cod\\codsrc\\src\\universal\\mem_firstfit.cpp",
                            178,
                            0,
                            "%s",
                            "hunk->free_blocks!=NULL") )
            {
                __debugbreak();
            }
            while ( scan )
            {
                if ( scan > free_link )
                {
                    if ( last )
                    {
                        free_link->next = scan;
                        last->next = free_link;
                    }
                    else
                    {
                        free_link->next = (_firstfit_heapnode *)PTR32_DECODE(_user[1].flags);
                        _user[1].flags = PTR32_ENCODE(free_link);
                    }
                    if ( last && (_firstfit_heapnode *)((char *)last + last->size) == free_link )
                    {
                        last->size += free_link->size;
                        last->next = free_link->next;
                        free_link = last;
                    }
                    if ( free_link->next && (_firstfit_heapnode *)((char *)free_link + free_link->size) == free_link->next )
                    {
                        free_link->size += free_link->next->size;
                        free_link->next = free_link->next->next;
                    }
                    goto LABEL_24;
                }
                last = scan;
                scan = scan->next;
            }
            if ( !Assert_MyHandler(
                            "C:\\projects_pc\\cod\\codsrc\\src\\universal\\mem_firstfit.cpp",
                            220,
                            0,
                            "%s\n\t%s",
                            "0",
                            "invalid pointer passed into first fit free\n") )
                __debugbreak();
        }
        else if ( !Assert_MyHandler(
                                 "C:\\projects_pc\\cod\\codsrc\\src\\universal\\mem_firstfit.cpp",
                                 173,
                                 0,
                                 "%s\n\t%s",
                                 "0",
                                 "buffer overrun or underrun or illegal ptr detected") )
        {
            __debugbreak();
        }
LABEL_24:
        Sys_LeaveCriticalSection(CRITSECT_MEMFIRSTFIT);
    }
}

