// BOZportable native Vulkan renderer: Direct3D 9 shader bytecode (vs/ps 2.x and 3.0) -> Vulkan GLSL (compiled to
// SPIR-V with shaderc). The same front end as the Metal renderer's translator (src/metal/mtl_shader.cpp): every
// D3D9 register becomes a vec4 local and every instruction one statement; only the output language differs.
// Plain C++ so it can be tested on its own.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace bo1vk
{
struct Semantic
{
    uint8_t usage = 0, index = 0;
    bool operator==(const Semantic &o) const { return usage == o.usage && index == o.index; }
};

struct ShaderInfo
{
    bool ok = false;
    bool pixel = false;
    int major = 0, minor = 0;
    std::string error;

    struct Input
    {
        int reg;
        Semantic sem;
    };
    std::vector<Input> inputs;       // vs: v# register -> semantic
    std::vector<Semantic> varyings;  // vs outputs / ps inputs
    bool writesPointSize = false;

    int samplerType[16] = {}; // s# -> 2 (2D), 3 (cube), 4 (volume)
    uint32_t samplersUsed = 0;

    int maxConstF = -1;
    bool usesIntOrBool = false;
    uint32_t colorOutputs = 0;
    bool writesDepth = false;
    bool kills = false; // ps: texkill (discards pixels)
};

ShaderInfo AnalyzeShader(const uint32_t *code, size_t words);

// D3DDECLTYPE of each vertex shader input (indexed like ShaderInfo::inputs; -1 = not in the declaration)
struct VertexVariant
{
    std::vector<int> inputTypes;
    bool fadeColor = false; // (VR arms) the vertex colour's alpha passed on as the fade (attribute 15 -> varying 30)
};

struct PixelVariant
{
    std::vector<Semantic> provided; // varyings the vertex shader writes
    uint32_t depthSamplers = 0;     // the bound texture is a depth format
    uint32_t compareSamplers = 0;   // ... sampled with a shadow comparison
    bool srgbWrite = false;         // D3DRS_SRGBWRITEENABLE on a non-sRGB target view
    bool alphaTest = false;         // D3DRS_ALPHATESTENABLE && D3DRS_ALPHAFUNC != ALWAYS
    bool fadeDither = false;        // (VR arms) pixels dropped in an ordered pattern as the fade (varying 30) falls
};

bool TranslateVertexShader(const uint32_t *code, size_t words, const VertexVariant &v, std::string &glsl, ShaderInfo &info);
bool TranslatePixelShader(const uint32_t *code, size_t words, const PixelVariant &v, std::string &glsl, ShaderInfo &info);

// the varying location of a semantic (vertex outputs and pixel inputs agree on it)
int VaryingLocation(Semantic s);

// descriptor bindings (set 0, push descriptors)
enum : int
{
    kBindVsConstF = 0, // uniform vec4 cf[256]
    kBindVsConstIB = 1,
    kBindDriver = 2,
    kBindPsConstF = 3, // uniform vec4 cf[224]
    kBindPsConstIB = 4,
    kBindVsSampler0 = 8,  // vertex texture fetch s0..3 (D3DVERTEXTEXTURESAMPLER0..3)
    kBindPsSampler0 = 16, // pixel s0..15
};

// per-draw values the shaders read (kBindDriver, std140)
struct DriverUniforms
{
    float halfPixel[2];
    float alphaRef;
    int alphaFunc; // D3DCMPFUNC, 8 = always
};
} // namespace bo1vk
