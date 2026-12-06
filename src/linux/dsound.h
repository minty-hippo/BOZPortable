#pragma once
#include "compat.h"

struct tWAVEFORMATEX {
    uint16_t wFormatTag;
    uint16_t nChannels;
    uint32_t nSamplesPerSec;
    uint32_t nAvgBytesPerSec;
    uint16_t nBlockAlign;
    uint16_t wBitsPerSample;
    uint16_t cbSize;
};
typedef tWAVEFORMATEX WAVEFORMATEX;

struct IDirectSoundBuffer {
    long QueryInterface(const void*, void**) { return -1; }
    unsigned long AddRef() { return 1; }
    unsigned long Release() { return 0; }
    long GetCurrentPosition(uint32_t* p1, uint32_t* p2) { if (p1) *p1 = 0; if (p2) *p2 = 0; return -1; }
    long Lock(uint32_t, uint32_t, void**, uint32_t*, void**, uint32_t*, uint32_t) { return -1; }
    long Unlock(void*, uint32_t, void*, uint32_t) { return -1; }
    long Play(uint32_t, uint32_t, uint32_t) { return -1; }
    long Stop() { return 0; }
    long SetCurrentPosition(uint32_t) { return 0; }
    long SetVolume(long) { return 0; }
    long SetFrequency(uint32_t) { return 0; }
    long GetStatus(uint32_t* s) { if (s) *s = 0; return 0; }
    long Restore() { return 0; }
};
typedef IDirectSoundBuffer* LPDIRECTSOUNDBUFFER;
typedef IDirectSoundBuffer* LPDIRECTSOUNDBUFFER8;
typedef IDirectSoundBuffer  IDirectSoundBuffer8;

struct IDirectSoundCaptureBuffer {
    long QueryInterface(const void*, void**) { return -1; }
    unsigned long AddRef() { return 1; }
    unsigned long Release() { return 0; }
    long GetCurrentPosition(uint32_t* p1, uint32_t* p2) { if (p1) *p1 = 0; if (p2) *p2 = 0; return -1; }
    long Lock(uint32_t, uint32_t, void**, uint32_t*, void**, uint32_t*, uint32_t) { return -1; }
    long Unlock(void*, uint32_t, void*, uint32_t) { return -1; }
    long Start(uint32_t) { return -1; }
    long Stop() { return 0; }
};
typedef IDirectSoundCaptureBuffer* LPDIRECTSOUNDCAPTUREBUFFER;
typedef IDirectSoundCaptureBuffer* LPDIRECTSOUNDCAPTUREBUFFER8;
typedef IDirectSoundCaptureBuffer  IDirectSoundCaptureBuffer8;

struct IDirectSound8 {
    long Release() { return 0; }
    long CreateSoundBuffer(const void*, LPDIRECTSOUNDBUFFER*, void*) { return -1; }
    long SetCooperativeLevel(HWND, uint32_t) { return 0; }
};
typedef IDirectSound8* LPDIRECTSOUND8;

struct IDirectSoundCapture {
    long Release() { return 0; }
    long CreateCaptureBuffer(const void*, LPDIRECTSOUNDCAPTUREBUFFER*, void*) { return -1; }
};
typedef IDirectSoundCapture* LPDIRECTSOUNDCAPTURE;

typedef struct _DSBUFFERDESC {
    uint32_t       dwSize;
    uint32_t       dwFlags;
    uint32_t       dwBufferBytes;
    uint32_t       dwReserved;
    tWAVEFORMATEX* lpwfxFormat;
    GUID           guid3DAlgorithm;
} DSBUFFERDESC, *LPDSBUFFERDESC;

typedef struct _DSCBUFFERDESC {
    uint32_t       dwSize;
    uint32_t       dwFlags;
    uint32_t       dwBufferBytes;
    uint32_t       dwReserved;
    tWAVEFORMATEX* lpwfxFormat;
    uint32_t       dwFXCount;
    void*          lpDSCFXDesc;
} DSCBUFFERDESC, *LPDSCBUFFERDESC;

extern "C" long DirectSoundCreate8(const void* lpcGuidDevice, void* ppDS8, void* pUnkOuter);
extern "C" long DirectSoundCaptureCreate8(const void* lpcGuidDevice, void* ppDSC8, void* pUnkOuter);
inline long DirectSoundCaptureCreate(const void* lpcGuidDevice, void* ppDSC, void* pUnkOuter) {
    return DirectSoundCaptureCreate8(lpcGuidDevice, ppDSC, pUnkOuter);
}
