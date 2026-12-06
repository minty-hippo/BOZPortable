#pragma once
#include <d3d9.h>
#include <cstdint>

struct D3DXVECTOR2 { float x, y; };
struct D3DXVECTOR3 { float x, y, z; };
struct D3DXVECTOR4 { float x, y, z, w; };
struct D3DXMATRIX  { float m[4][4]; };

#ifndef D3DX_PI
#define D3DX_PI 3.14159265358979323846f
#endif

enum D3DXIMAGE_FILEFORMAT {
    D3DXIFF_BMP = 0,
    D3DXIFF_JPG = 1,
    D3DXIFF_TGA = 2,
    D3DXIFF_PNG = 3,
    D3DXIFF_DDS = 4,
    D3DXIFF_PPM = 5,
    D3DXIFF_DIB = 6,
    D3DXIFF_HDR = 7,
    D3DXIFF_PFM = 8,
};

struct ID3DXBuffer {
    virtual long          __stdcall QueryInterface(const void*, void**) = 0;
    virtual unsigned long __stdcall AddRef() = 0;
    virtual unsigned long __stdcall Release() = 0;
    virtual void*         __stdcall GetBufferPointer() = 0;
    virtual unsigned long __stdcall GetBufferSize() = 0;
};
typedef ID3DXBuffer* LPD3DXBUFFER;

typedef struct _D3DXSEMANTIC {
    uint32_t Usage;
    uint32_t UsageIndex;
} D3DXSEMANTIC, *LPD3DXSEMANTIC;

typedef struct _D3DXSHADER_CONSTANTINFO {
    uint32_t Name;
    uint16_t RegisterSet;
    uint16_t RegisterIndex;
    uint16_t RegisterCount;
    uint16_t Reserved;
    uint32_t TypeInfo;
    uint32_t DefaultValue;
} D3DXSHADER_CONSTANTINFO, *LPD3DXSHADER_CONSTANTINFO;

typedef struct _D3DXSHADER_CONSTANTTABLE {
    uint32_t Size;
    uint32_t Creator;
    uint32_t Version;
    uint32_t Constants;
    uint32_t ConstantInfo;
    uint32_t Flags;
    uint32_t Target;
} D3DXSHADER_CONSTANTTABLE, *LPD3DXSHADER_CONSTANTTABLE;

struct ID3DXConstantTable {
    virtual long          __stdcall QueryInterface(const void*, void**) = 0;
    virtual unsigned long __stdcall AddRef() = 0;
    virtual unsigned long __stdcall Release() = 0;
    virtual void*         __stdcall GetBufferPointer() = 0;
    virtual unsigned long __stdcall GetBufferSize() = 0;
};
typedef ID3DXConstantTable* LPD3DXCONSTANTTABLE;

inline long D3DXGetShaderConstantTable(const DWORD* pFunction, LPD3DXCONSTANTTABLE* ppConstantTable) {
    (void)pFunction;
    if (ppConstantTable) *ppConstantTable = nullptr;
    return static_cast<long>(0x80004001L);
}

inline long D3DXCreateBuffer(uint32_t numBytes, LPD3DXBUFFER* ppBuffer) {
    (void)numBytes;
    if (ppBuffer) *ppBuffer = nullptr;
    return static_cast<long>(0x80004001L);
}
inline long D3DXGetShaderInputSemantics(const DWORD* pFunction, D3DXSEMANTIC* pSemantics, unsigned int* pCount) {
    (void)pFunction; (void)pSemantics;
    if (pCount) *pCount = 0;
    return static_cast<long>(0x80004001L);
}
inline long D3DXGetShaderOutputSemantics(const DWORD* pFunction, D3DXSEMANTIC* pSemantics, unsigned int* pCount) {
    (void)pFunction; (void)pSemantics;
    if (pCount) *pCount = 0;
    return static_cast<long>(0x80004001L);
}

extern "C" {
    D3DXMATRIX*  D3DXMatrixIdentity(D3DXMATRIX* out);
    D3DXMATRIX*  D3DXMatrixTranspose(D3DXMATRIX* out, const D3DXMATRIX* in);
    D3DXMATRIX*  D3DXMatrixMultiply(D3DXMATRIX* out, const D3DXMATRIX* a, const D3DXMATRIX* b);
    D3DXMATRIX*  D3DXMatrixInverse(D3DXMATRIX* out, float* pDeterminant, const D3DXMATRIX* in);
    D3DXVECTOR3* D3DXVec3Normalize(D3DXVECTOR3* out, const D3DXVECTOR3* v);
    D3DXVECTOR3* D3DXVec3Cross(D3DXVECTOR3* out, const D3DXVECTOR3* a, const D3DXVECTOR3* b);
    D3DXVECTOR3* D3DXVec3TransformCoord(D3DXVECTOR3* out, const D3DXVECTOR3* v, const D3DXMATRIX* m);
    long         D3DXCompileShader(const char*, uint32_t, const void*, void*, const char*,
                                   const char*, uint32_t, void**, void**, void**);
    long         D3DXSaveSurfaceToFileA(const char*, uint32_t, void*, const void*, const void*);
}

template <typename A, typename B, typename C>
inline long D3DXCompileShader(const char* src, uint32_t len, const void* defines, void* include,
                              const char* entry, const char* profile, uint32_t flags,
                              A** ppShader, B ppErrorMsgs, C ppConstantTable) {
    return D3DXCompileShader(src, len, defines, include, entry, profile, flags,
                             reinterpret_cast<void**>(ppShader),
                             reinterpret_cast<void**>(ppErrorMsgs),
                             reinterpret_cast<void**>(ppConstantTable));
}