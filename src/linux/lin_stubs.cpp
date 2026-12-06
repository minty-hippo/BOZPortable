#include "compat.h"

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <d3d9.h>

// ============================================================================
// 1. STEAMWORKS API STUBS (replaces steam_api.lib)
// ============================================================================
extern "C" {

bool  SteamAPI_Init()                                                  { return false; }
bool  SteamAPI_InitSafe()                                              { return false; }
void  SteamAPI_Shutdown()                                              {}
void  SteamAPI_RunCallbacks()                                          {}
bool  SteamAPI_IsSteamRunning()                                        { return false; }
bool  SteamAPI_RestartAppIfNecessary(uint32_t unOwnAppID)              { (void)unOwnAppID; return false; }
void  SteamAPI_RegisterCallback(void* pCallback, int iCallback)        { (void)pCallback; (void)iCallback; }
void  SteamAPI_UnregisterCallback(void* pCallback)                     { (void)pCallback; }
void  SteamAPI_RegisterCallResult(void* pCallback, uint64_t hAPICall)  { (void)pCallback; (void)hAPICall; }
void  SteamAPI_UnregisterCallResult(void* pCallback, uint64_t hAPICall){ (void)pCallback; (void)hAPICall; }

void* SteamUser()               { return nullptr; }
void* SteamFriends()            { return nullptr; }
void* SteamUtils()              { return nullptr; }
void* SteamMatchmaking()        { return nullptr; }
void* SteamUserStats()          { return nullptr; }
void* SteamApps()               { return nullptr; }
void* SteamNetworking()         { return nullptr; }
void* SteamRemoteStorage()      { return nullptr; }
void* SteamMatchmakingServers() { return nullptr; }

bool  SteamGameServer_Init(uint32_t ip, uint16_t port, uint16_t gamePort,
                           uint16_t queryPort, int serverMode, const char* version) {
    (void)ip; (void)port; (void)gamePort; (void)queryPort; (void)serverMode; (void)version;
    return false;
}
void  SteamGameServer_Shutdown()      {}
void  SteamGameServer_RunCallbacks()  {}
void* SteamGameServer()               { return nullptr; }

} // extern "C"

// ============================================================================
// 2. DXERR & D3DX9 MATH / SHADER HELPERS (replaces dxerr.lib & d3dx9.lib)
// ============================================================================
struct D3DXVECTOR3 { float x, y, z; };
struct D3DXVECTOR4 { float x, y, z, w; };
struct D3DXMATRIX  { float m[4][4]; };

extern "C" {

const char* DXGetErrorStringA(long hr) {
    switch (hr) {
        case 0x00000000L: return "D3D_OK";
        case static_cast<long>(0x88760868L): return "D3DERR_DEVICELOST";
        case static_cast<long>(0x88760869L): return "D3DERR_DEVICENOTRESET";
        case static_cast<long>(0x8876086AL): return "D3DERR_NOTAVAILABLE";
        case static_cast<long>(0x8876086CL): return "D3DERR_INVALIDCALL";
        case static_cast<long>(0x8007000EL): return "E_OUTOFMEMORY";
        case static_cast<long>(0x80004001L): return "E_NOTIMPL";
        default:                             return "D3DERR_UNKNOWN";
    }
}

const char* DXGetErrorDescriptionA(long hr) {
    return DXGetErrorStringA(hr);
}

D3DXMATRIX* D3DXMatrixIdentity(D3DXMATRIX* out) {
    memset(out, 0, sizeof(D3DXMATRIX));
    out->m[0][0] = out->m[1][1] = out->m[2][2] = out->m[3][3] = 1.0f;
    return out;
}

D3DXMATRIX* D3DXMatrixTranspose(D3DXMATRIX* out, const D3DXMATRIX* in) {
    D3DXMATRIX tmp;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c)
            tmp.m[r][c] = in->m[c][r];
    *out = tmp;
    return out;
}

D3DXMATRIX* D3DXMatrixMultiply(D3DXMATRIX* out, const D3DXMATRIX* a, const D3DXMATRIX* b) {
    D3DXMATRIX tmp{};
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
            tmp.m[r][c] = a->m[r][0] * b->m[0][c]
                        + a->m[r][1] * b->m[1][c]
                        + a->m[r][2] * b->m[2][c]
                        + a->m[r][3] * b->m[3][c];
        }
    }
    *out = tmp;
    return out;
}

D3DXMATRIX* D3DXMatrixInverse(D3DXMATRIX* out, float* pDeterminant, const D3DXMATRIX* in) {
    const float* m = &in->m[0][0];
    float inv[16];

    inv[0]  =  m[5]*m[10]*m[15] - m[5]*m[11]*m[14] - m[9]*m[6]*m[15] + m[9]*m[7]*m[14] + m[13]*m[6]*m[11] - m[13]*m[7]*m[10];
    inv[4]  = -m[4]*m[10]*m[15] + m[4]*m[11]*m[14] + m[8]*m[6]*m[15] - m[8]*m[7]*m[14] - m[12]*m[6]*m[11] + m[12]*m[7]*m[10];
    inv[8]  =  m[4]*m[9]*m[15]  - m[4]*m[11]*m[13] - m[8]*m[5]*m[15] + m[8]*m[7]*m[13] + m[12]*m[5]*m[11] - m[12]*m[7]*m[9];
    inv[12] = -m[4]*m[9]*m[14]  + m[4]*m[10]*m[13] + m[8]*m[5]*m[14] - m[8]*m[6]*m[13] - m[12]*m[5]*m[10] + m[12]*m[6]*m[9];

    inv[1]  = -m[1]*m[10]*m[15] + m[1]*m[11]*m[14] + m[9]*m[2]*m[15] - m[9]*m[3]*m[14] - m[13]*m[2]*m[11] + m[13]*m[3]*m[10];
    inv[5]  =  m[0]*m[10]*m[15] - m[0]*m[11]*m[14] - m[8]*m[2]*m[15] + m[8]*m[3]*m[14] + m[12]*m[2]*m[11] - m[12]*m[3]*m[10];
    inv[9]  = -m[0]*m[9]*m[15]  + m[0]*m[11]*m[13] + m[8]*m[1]*m[15] - m[8]*m[3]*m[13] - m[12]*m[1]*m[11] + m[12]*m[3]*m[9];
    inv[13] =  m[0]*m[9]*m[14]  - m[0]*m[10]*m[13] - m[8]*m[1]*m[14] + m[8]*m[2]*m[13] + m[12]*m[1]*m[10] - m[12]*m[2]*m[9];

    inv[2]  =  m[1]*m[6]*m[15]  - m[1]*m[7]*m[14]  - m[5]*m[2]*m[15] + m[5]*m[3]*m[14] + m[13]*m[2]*m[7]  - m[13]*m[3]*m[6];
    inv[6]  = -m[0]*m[6]*m[15]  + m[0]*m[7]*m[14]  + m[4]*m[2]*m[15] - m[4]*m[3]*m[14] - m[12]*m[2]*m[7]  + m[12]*m[3]*m[6];
    inv[10] =  m[0]*m[5]*m[15]  - m[0]*m[7]*m[13]  - m[4]*m[1]*m[15] + m[4]*m[3]*m[13] + m[12]*m[1]*m[7]  - m[12]*m[3]*m[5];
    inv[14] = -m[0]*m[5]*m[14]  + m[0]*m[6]*m[13]  + m[4]*m[1]*m[14] - m[4]*m[2]*m[13] - m[12]*m[1]*m[6]  + m[12]*m[2]*m[5];

    inv[3]  = -m[1]*m[6]*m[11]  + m[1]*m[7]*m[10]  + m[5]*m[2]*m[11] - m[5]*m[3]*m[10] - m[9]*m[2]*m[7]   + m[9]*m[3]*m[6];
    inv[7]  =  m[0]*m[6]*m[11]  - m[0]*m[7]*m[10]  - m[4]*m[2]*m[11] + m[4]*m[3]*m[10] + m[8]*m[2]*m[7]   - m[8]*m[3]*m[6];
    inv[11] = -m[0]*m[5]*m[11]  + m[0]*m[7]*m[9]   + m[4]*m[1]*m[11] - m[4]*m[3]*m[9]  - m[8]*m[1]*m[7]   + m[8]*m[3]*m[5];
    inv[15] =  m[0]*m[5]*m[10]  - m[0]*m[6]*m[9]   - m[4]*m[1]*m[10] + m[4]*m[2]*m[9]  + m[8]*m[1]*m[6]   - m[8]*m[2]*m[5];

    float det = m[0]*inv[0] + m[1]*inv[4] + m[2]*inv[8] + m[3]*inv[12];
    if (pDeterminant) *pDeterminant = det;
    if (fabsf(det) < 1e-12f) return nullptr;

    float invDet = 1.0f / det;
    float* dst = &out->m[0][0];
    for (int i = 0; i < 16; ++i) dst[i] = inv[i] * invDet;
    return out;
}

D3DXVECTOR3* D3DXVec3Normalize(D3DXVECTOR3* out, const D3DXVECTOR3* v) {
    float lenSq = v->x * v->x + v->y * v->y + v->z * v->z;
    if (lenSq > 0.0f) {
        float inv = 1.0f / sqrtf(lenSq);
        out->x = v->x * inv;
        out->y = v->y * inv;
        out->z = v->z * inv;
    } else {
        out->x = out->y = out->z = 0.0f;
    }
    return out;
}

D3DXVECTOR3* D3DXVec3Cross(D3DXVECTOR3* out, const D3DXVECTOR3* a, const D3DXVECTOR3* b) {
    D3DXVECTOR3 tmp{
        a->y * b->z - a->z * b->y,
        a->z * b->x - a->x * b->z,
        a->x * b->y - a->y * b->x
    };
    *out = tmp;
    return out;
}

D3DXVECTOR3* D3DXVec3TransformCoord(D3DXVECTOR3* out, const D3DXVECTOR3* v, const D3DXMATRIX* m) {
    float x = v->x * m->m[0][0] + v->y * m->m[1][0] + v->z * m->m[2][0] + m->m[3][0];
    float y = v->x * m->m[0][1] + v->y * m->m[1][1] + v->z * m->m[2][1] + m->m[3][1];
    float z = v->x * m->m[0][2] + v->y * m->m[1][2] + v->z * m->m[2][2] + m->m[3][2];
    float w = v->x * m->m[0][3] + v->y * m->m[1][3] + v->z * m->m[2][3] + m->m[3][3];
    float invW = (fabsf(w) > 1e-12f) ? (1.0f / w) : 1.0f;
    out->x = x * invW;
    out->y = y * invW;
    out->z = z * invW;
    return out;
}

long D3DXCompileShader(const char* src, uint32_t len, const void* defines, void* include,
                       const char* entry, const char* profile, uint32_t flags,
                       void** ppShader, void** ppErrorMsgs, void** ppConstantTable) {
    (void)src; (void)len; (void)defines; (void)include; (void)entry; (void)profile; (void)flags;
    if (ppShader) *ppShader = nullptr;
    if (ppErrorMsgs) *ppErrorMsgs = nullptr;
    if (ppConstantTable) *ppConstantTable = nullptr;
    return static_cast<long>(0x80004001L);
}

// BOZportable: screenshots (screenshotJpeg / screenshot / bo1_shots) were a stub that saved nothing. This writes the
// (system-memory, 32-bit) surface as a 24-bit BMP whatever format was asked for, with the file's extension changed to
// .bmp so viewers open it.
long D3DXSaveSurfaceToFileA(const char* destFile, uint32_t destFormat, void* srcSurface,
                            const void* srcPalette, const void* srcRect) {
    (void)destFormat; (void)srcPalette;
    IDirect3DSurface9* surface = static_cast<IDirect3DSurface9*>(srcSurface);
    if (!destFile || !surface)
        return static_cast<long>(0x80004005L);
    D3DSURFACE_DESC desc;
    if (FAILED(surface->GetDesc(&desc)))
        return static_cast<long>(0x80004005L);
    if (desc.Format != D3DFMT_X8R8G8B8 && desc.Format != D3DFMT_A8R8G8B8)
        return static_cast<long>(0x80004001L);
    const RECT* rc = static_cast<const RECT*>(srcRect);
    RECT full = { 0, 0, static_cast<LONG>(desc.Width), static_cast<LONG>(desc.Height) };
    if (!rc)
        rc = &full;
    const int w = rc->right - rc->left, h = rc->bottom - rc->top;
    if (w <= 0 || h <= 0)
        return static_cast<long>(0x80004005L);
    D3DLOCKED_RECT lr;
    if (FAILED(surface->LockRect(&lr, rc, D3DLOCK_READONLY)))
        return static_cast<long>(0x80004005L);
    char path[1024];
    snprintf(path, sizeof(path), "%s", destFile);
    if (char* dot = strrchr(path, '.'))
        snprintf(dot, sizeof(path) - (dot - path), ".bmp");
    FILE* f = fopen(path, "wb");
    if (!f) {
        surface->UnlockRect();
        return static_cast<long>(0x80004005L);
    }
    const int rowBytes = (w * 3 + 3) & ~3;
    const uint32_t dataSize = static_cast<uint32_t>(rowBytes) * h;
    uint8_t hdr[54] = { 'B', 'M' };
    auto put32 = [&](int at, uint32_t v) { hdr[at] = v & 0xFF; hdr[at + 1] = (v >> 8) & 0xFF; hdr[at + 2] = (v >> 16) & 0xFF; hdr[at + 3] = v >> 24; };
    put32(2, 54 + dataSize);
    put32(10, 54);
    put32(14, 40);
    put32(18, static_cast<uint32_t>(w));
    put32(22, static_cast<uint32_t>(h));
    hdr[26] = 1;
    hdr[28] = 24;
    put32(34, dataSize);
    fwrite(hdr, 1, sizeof(hdr), f);
    uint8_t* row = static_cast<uint8_t*>(malloc(rowBytes));
    for (int y = h - 1; y >= 0; --y) { // BMP rows bottom-up
        const uint8_t* src = static_cast<const uint8_t*>(lr.pBits) + static_cast<size_t>(y) * lr.Pitch;
        memset(row, 0, rowBytes);
        for (int x = 0; x < w; ++x) {
            row[x * 3 + 0] = src[x * 4 + 0];
            row[x * 3 + 1] = src[x * 4 + 1];
            row[x * 3 + 2] = src[x * 4 + 2];
        }
        fwrite(row, 1, rowBytes, f);
    }
    free(row);
    fclose(f);
    surface->UnlockRect();
    return 0;
}

} // extern "C"

bool g_steamInitialized = false;
bool g_steamAPIInitialized = false;
extern "C" {
    int SteamAPI_GetHSteamUser() { return 0; }
    int SteamGameServer_GetHSteamUser() { return 0; }
    void* SteamInternal_CreateInterface(const char*) { return nullptr; }
    void* SteamInternal_FindOrCreateUserInterface(int, const char*) { return nullptr; }
    void* SteamInternal_FindOrCreateGameServerInterface(int, const char*) { return nullptr; }
    void* SteamInternal_ContextInit(void*) {
        static void* s_nullInterface = nullptr;
        return &s_nullInterface;
    }
}

#if !defined(_WIN32) // Windows x64 keeps the native win32/ layer for these subsystems
// ============================================================================
// 3. VOICE CAPTURE / LEGACY DSOUND & WINMM STUBS
// (Main playback uses SDL3 AudioStream in lin_audio.cpp)
// ============================================================================
extern "C" {

long DirectSoundCreate8(const void* lpcGuidDevice, void** ppDS8, void* pUnkOuter) {
    (void)lpcGuidDevice; (void)pUnkOuter;
    if (ppDS8) *ppDS8 = nullptr;
    return static_cast<long>(0x88780078L); // DSERR_NODRIVER
}

long DirectSoundCaptureCreate8(const void* lpcGuidDevice, void** ppDSC8, void* pUnkOuter) {
    (void)lpcGuidDevice; (void)pUnkOuter;
    if (ppDSC8) *ppDSC8 = nullptr;
    return static_cast<long>(0x88780078L); // DSERR_NODRIVER
}

long DirectSoundEnumerateA(void* cb, void* ctx) {
    (void)cb; (void)ctx;
    return 0;
}

uint32_t timeBeginPeriod(uint32_t uPeriod) { (void)uPeriod; return 0; }
uint32_t timeEndPeriod(uint32_t uPeriod)   { (void)uPeriod; return 0; }

} // extern "C"

// ============================================================================
// Engine Subsystems Stubs (Steamworks, NvAPI, DebugNet, GamerProfile, Voice, GPad, Tasks)
// ============================================================================
#include <win32/win_gamepad.h>
#include <win32/win_gamerprofile.h>
#include <win32/win_voice.h>
#include <win32/win_tasks.h>
#include <win32/win_net.h>
#include <win32/win_input.h>
#include <win32/win_content.h>
#include <win32/win_stream.h>
#include <win32/win_workercmds.h>
#include <gfx_d3d/r_workercmds.h>
#include <win32/win_main.h>

// Input / Gamepad
extern void Lin_PumpEvents();
void __cdecl IN_Frame() { Lin_PumpEvents(); }
void __cdecl IN_SetCursorPos(unsigned int, unsigned int) {}
void __cdecl IN_ShowSystemCursor(bool) {}

static dvar_t g_gpadEnabledFallback = []() {
    dvar_t d{};
    d.name = "gpad_enabled";
    d.current.enabled = false;
    d.latched.enabled = false;
    return d;
}();
const dvar_t* gpad_enabled = &g_gpadEnabledFallback;
void GPad_InitAll() {}
void __cdecl GPad_UpdateAll() {}
int GPad_RefreshAll() { return 0; }
void __cdecl GPad_Check(int) {}
bool __cdecl GPad_IsActive(int) { return false; }
double __cdecl GPad_GetButton(int, GamePadButton) { return 0.0; }
bool __cdecl GPad_ButtonRequiresUpdates(int, GamePadButton) { return false; }
bool __cdecl GPad_IsButtonPressed(int, GamePadButton) { return false; }
bool __cdecl GPad_IsButtonReleased(int, GamePadButton) { return false; }
double __cdecl GPad_GetStick(int, GamePadStick) { return 0.0; }
bool __cdecl GPad_IsStickPressed(int, GamePadStick, GamePadStickDir) { return false; }
bool __cdecl GPad_GetStickChangedToPressedState(int, GamePadStick, GamePadStickDir, bool) { return false; }
bool __cdecl GPad_IsStickReleased(int, GamePadStick, GamePadStickDir) { return false; }

// GamerProfile
static GamerSettingState g_dummyProfile{};
GamerSettingState* __cdecl GamerProfile_GetProfileSettings(int) { return &g_dummyProfile; }
bool __cdecl GamerProfile_IsProfileLoggedIn(int) { return true; }
bool __cdecl GamerProfile_WasErrorOnRead(int) { return false; }
int __cdecl GamerProfile_GetPlaylistNum(int) { return 0; }
void __cdecl GamerProfile_SetPlaylistNum(int, int) {}
void __cdecl GamerProfile_ExecControllerBindings(int) {}
void __cdecl GamerProfile_UpdateDvarsFromProfile(int) {}
void __cdecl GamerProfile_UpdateProfileFromDvars(int, profileWriteState_t) {}
void __cdecl GamerProfile_SaveProfile(int) {}
void __cdecl GamerProfile_CreateExeBindingsConfig(int) {}
void __cdecl GamerProfile_AppendDvarListToConfig(char*, unsigned int, const char**) {}
void __cdecl GamerProfile_CreateCommonBindingsConfig(int) {}
bool __cdecl GamerProfile_IsNewLocalProfile(int) { return false; }
void __cdecl GamerProfile_InitAllProfiles() {}
void __cdecl GamerProfile_LogInProfile(int) {}
void __cdecl GamerProfile_LogOutProfile(int) {}

// TaskManager
void __cdecl TaskManager_ClearOverlappedTasks(overlappedTask*) {}
overlappedTask* __cdecl TaskManager_GetOpenTaskSlot(overlappedTask*, int, int) { return nullptr; }
void __cdecl TaskManager_ClearTask(overlappedTask*) {}
char __cdecl TaskManager_AnyTaskInProgress(overlappedTask*) { return 0; }
char __cdecl TaskManager_TaskIsInProgress(overlappedTask*, int) { return 0; }
void* __cdecl TaskManager_GetTaskData(overlappedTask*) { return nullptr; }

// Voice
float voice_current_scaler = 1.0f;
bool __cdecl Voice_Init() { return true; }
void __cdecl Voice_StopClientSamples() {}
void __cdecl Voice_Shutdown() {}
double __cdecl Voice_GetVoiceLevel() { return 0.0; }
void __cdecl Voice_Playback() {}
int __cdecl Voice_GetLocalVoiceData() { return 0; }
void __cdecl Voice_IncomingVoiceData(unsigned __int8, unsigned __int8*, int) {}
bool __cdecl Voice_IsClientTalking(unsigned int) { return false; }
char __cdecl Voice_StartRecording() { return 0; }
char __cdecl Voice_StopRecording() { return 0; }
int __cdecl Live_GetClientNumForXuid(const SessionData_s*, unsigned __int64) { return -1; }

// Remote Debug Socket
void __cdecl Sys_DebugSocketError(const char*) {}
int __cdecl Sys_IsRemoteDebugServer() { return 0; }
char __cdecl Sys_StartRemoteDebugServer() { return 0; }
void __cdecl NET_ShutdownDebug() {}
void __cdecl NET_RestartDebug() {}
int __cdecl Sys_ReadDebugSocketData(char*, int, int) { return 0; }
int __cdecl Sys_ReadDebugSocketInt() { return 0; }
char* __cdecl Sys_ReadDebugSocketString() { return const_cast<char*>(""); }
void __cdecl Sys_WriteDebugSocketData(unsigned __int8*, int) {}
void __cdecl Sys_WriteDebugSocketInt(int) {}
void __cdecl Sys_FlushDebugSocketData() {}
bool __cdecl Sys_DebugSocketReady(int) { return false; }
void __cdecl Sys_WriteDebugSocketMessageType(unsigned __int8) {}
void __cdecl Sys_EndWriteDebugSocket() {}
void __cdecl Sys_WriteDebugSocketString(char*) {}
int __cdecl Sys_UpdateDebugSocket() { return 0; }
int __cdecl Sys_ReadDebugSocketMessageType(unsigned __int8*, int) { return 0; }
void __cdecl Sys_AckDebugSocket() {}

// Content, Stream, Workers, Misc
int __cdecl Content_GetAvailableContentPacks() { return 0; }
char __cdecl Stream_Init() { return 1; }
bool __cdecl PC_StartWithNoSounds() { return false; }
#include <tl/jobqueue/jobqueue_all.h>
#include <universal/com_workercmds.h>
#include <qcommon/threads.h>

static int __cdecl SetupWorkerThread(jqBatch* batch) {
    Sys_InitThread(batch->ParamData[0] + 2);
    return 0;
}

static volatile unsigned int nuge_physicsLimit = 1;
static int __cdecl nuge_physicsCallback_impl(jqBatch* batch) {
    jqBatch* realbatch = (jqBatch*)jqLockData(batch);
    realbatch->Module->Code(realbatch);
    jqUnlockData(batch);
    return 0;
}

jqModule nuge_physicsModule = {
    "nuge_physics",
    JQ_WORKER_GENERIC,
    nuge_physicsCallback_impl,
};
jqWorkerCmd nuge_physicsWorkerCmd = { &nuge_physicsModule, sizeof(jqBatch), 0, 0, &nuge_physicsLimit, nullptr, 0u };

static jqModule setup_worker_threadsModule = {
    "setup_worker_threads",
    JQ_WORKER_GENERIC,
    SetupWorkerThread,
};

void __cdecl IW_task_manager_add_batch(jqBatch* ptr) {
    Sys_AddWorkerCmdInternal(&nuge_physicsWorkerCmd, reinterpret_cast<unsigned __int8*>(ptr), 0);
}

void __cdecl IW_task_manager_flush() {
    Sys_WaitWorkerCmdInternal(&nuge_physicsWorkerCmd);
}

void __cdecl R_InitWorkerThreads() {
    jqInit();
    jqEnableWorkers(12);
    jqSetBatchDataHeapSize(0x4000u, 0x10u);
    jqStart();

    jqBatch batch{};
    batch.Module = &setup_worker_threadsModule;
    batch.ParamData[0] = 0;
    jqAddBatch(&batch, jqGetWorkerQueue(4));
    batch.ParamData[0] = 1;
    jqAddBatch(&batch, jqGetWorkerQueue(8));

    jqFlush(0, 0);
    Sys_InitWorkerThreadContext();
    Sys_WorkerCmdInit();
}

__int16 __cdecl BigShort(__int16 l) {
    return static_cast<__int16>((static_cast<unsigned short>(l) >> 8) | (static_cast<unsigned short>(l) << 8));
}

#endif // !_WIN32

#include <binklib/bink.h>
#ifndef RADEXPLINK
#define RADEXPLINK
#endif
extern "C" void RADEXPLINK BinkGetRealtime(HBINK, BINKREALTIME PTR4* run, U32) {
    if (run) {
        memset(run, 0, sizeof(*run));
    }
}

#ifdef _WIN32
#include <string>
std::string Lin_ResolveCaseInsensitivePath(const char* rawPath) {
    return rawPath ? rawPath : "";
}
#endif

// Steam Auth / Client Ticket Stubs (matching win_steam.h)
#include <qcommon/net_chan_mp.h>
#include <win32/win_steam.h>

#ifdef _WIN32
void Steam_Init() {}
void Steam_PrintInitStatus() {}
#endif

bool Steam_UpdateClientAuthTicket(netadr_t) { return false; }
bool Steam_GetRawClientTicket(unsigned char** pBuffer, uint32* pSize) {
    if (pBuffer) *pBuffer = nullptr;
    if (pSize) *pSize = 0;
    return false;
}
void Steam_CancelClientTicket() {}
uint64_t Steam_GetClientSteamID64() { return 0x110000100000001ULL; }
bool Steam_CheckClientTicket(const void*, uint32, uint64_t) { return true; }
void Steam_CheckClients() {}
void Steam_OnClientDropped(uint64_t) {}

// NvAPI Stereo Stubs
extern "C" {
    int NvAPI_Initialize() { return -1; }
    int NvAPI_Stereo_CreateHandleFromIUnknown(void*, void**) { return -1; }
    int NvAPI_Stereo_IsActivated(void*, unsigned char* isActivated) {
        if (isActivated) *isActivated = 0;
        return -1;
    }
    int NvAPI_Stereo_SetConvergence(void*, float) { return -1; }
    int NvAPI_Stereo_DestroyHandle(void*) { return -1; }
}

// BOZportable pad extras (portable/bo1_padfx.h): no SDL pad backend on this platform yet.
// (Windows x64 gets the real ones from win32/win_sdl_gamepad.cpp.)
#if !defined(_WIN32)
#include <portable/bo1_padfx.h>
void BO1Pad_Pulse(float, float, int, int) {}
void BO1Pad_SetShake(float, int) {}
void BO1Pad_RunScript() {}
bool BO1Pad_Simulating() { return false; }
void BO1Pad_SetHealth(float, bool, bool, int) {}
bool BO1Pad_TakeGyro(float *yawDeg, float *pitchDeg, int) { *yawDeg = *pitchDeg = 0.0f; return false; }
void BO1Pad_NoteInput(bool) {}
bool BO1Pad_PromptsUseGamepad() { return false; }
BO1PadStyle BO1Pad_Style() { return BO1PAD_STYLE_XBOX; }
void BO1Pad_LobbySetActive(bool) {}
int BO1Pad_LobbyUpdate() { return 1; }
const char *BO1Pad_LobbySlotName(int) { return nullptr; }
void BO1Pad_LobbyCommit(int) {}
#endif // !_WIN32

#if !defined(_WIN32)
// ---- POSIX (macOS / Linux) stand-ins for Windows-only modules -------------------------------------------------
// The port's own Vulkan renderer (gfx_d3d/r_vulkan.cpp) is Windows-only for now; on POSIX, DXVK-Native (D3D9 on
// Vulkan / MoltenVK) does the rendering, so the Vulkan backend reports itself as unavailable.
bool R_Vk_IsEnabled() { return false; }
bool R_Vk_IsInitialized() { return false; }
bool R_Vk_Init(HWND, int, int) { return false; }
void R_Vk_Shutdown() {}
void R_Vk_BindVertexShader(const void *, const uint32_t *, const char *) {}
void R_Vk_BindPixelShader(const void *, const uint32_t *, const char *) {}
void R_Vk_RecordDrawIndexed(uint32_t, uint32_t, uint32_t) {}
void R_Vk_Apply3DRenderScale(void *) {}
float R_Vk_GetDynamicRenderScale() { return 1.0f; }
bool R_Vk_PresentD3D9Backbuffer(void *) { return false; }
void R_Vk_MirrorBuffer(const void *, uint64_t, bool) {}

// The SDL controller-assignment layer (win32/win_sdl_gamepad.cpp) is Windows-only; POSIX input lives in lin_input.cpp.
int BO1Pad_GetCount() { return 0; }
const char *BO1Pad_GetName(int) { return nullptr; }
int BO1Pad_GetAssignedPadIndex(int) { return -1; }
void BO1Pad_AssignPad(int, int) {}
void BO1Pad_ResetDefaults() {}
bool BO1Pad_HasJoinPrompt() { return false; }
void CL_Splitscreen_ReleaseGamepad(int) {}
#endif // !_WIN32
