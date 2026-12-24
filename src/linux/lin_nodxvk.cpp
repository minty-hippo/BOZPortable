// BOZportable built without DXVK-Native (Linux arm64, BO1Z_DXVK=OFF; Android has the same in and_sys.cpp): the Direct3D
// 9 the engine talks to is the game's own on Vulkan (src/vulkan). DXVK's entry points that the shared code links
// against are here: the Vulkan renderer asks Direct3DCreate9 only for adapter details and does without them.
#include "d3d9.h"

extern "C" IDirect3D9 *WINAPI Direct3DCreate9(UINT)
{
    return nullptr;
}

extern "C" HRESULT WINAPI Direct3DCreate9Ex(UINT, IDirect3D9Ex **out)
{
    if (out)
        *out = nullptr;
    return E_FAIL;
}

// the PIX event markers the engine sets (DXVK provides them): nothing to mark
extern "C" int WINAPI D3DPERF_BeginEvent(D3DCOLOR, LPCWSTR)
{
    return 0;
}

extern "C" int WINAPI D3DPERF_EndEvent()
{
    return 0;
}
