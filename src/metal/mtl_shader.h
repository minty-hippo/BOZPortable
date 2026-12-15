// BOZportable Metal renderer: Direct3D 9 shader bytecode (vs/ps 2.x and 3.0) -> Metal Shading Language.
// Plain C++ (no Objective-C) so it can be tested on its own.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace bo1mtl
{
// a register's semantic: D3DDECLUSAGE and index
struct Semantic
{
    uint8_t usage = 0, index = 0;
    bool operator==(const Semantic &o) const { return usage == o.usage && index == o.index; }
};

// what the translator learnt about a shader
struct ShaderInfo
{
    bool ok = false;
    bool pixel = false;
    int major = 0, minor = 0;
    std::string error;

    // vertex shader inputs: v# register -> semantic
    struct Input
    {
        int reg;
        Semantic sem;
    };
    std::vector<Input> inputs;
    // vertex shader outputs / pixel shader inputs (by semantic)
    std::vector<Semantic> varyings;
    bool writesPointSize = false;

    // samplers: s# -> 2 (2D), 3 (cube), 4 (volume)
    int samplerType[16] = {};
    uint32_t samplersUsed = 0;

    int maxConstF = -1;        // highest c# read (or 255 / 223 with relative addressing)
    bool usesIntOrBool = false; // reads i# / b#
    uint32_t colorOutputs = 0;  // ps: oC# written
    bool writesDepth = false;
};

// parses the bytecode (no code generation): inputs, outputs, samplers, constants
ShaderInfo AnalyzeShader(const uint32_t *code, size_t words);

// D3DDECLTYPE of each vertex shader input (indexed like ShaderInfo::inputs; -1 = not in the declaration)
struct VertexVariant
{
    std::vector<int> inputTypes;
};

// pixel shader variant: which varyings the vertex shader provides, and how each sampler is bound
struct PixelVariant
{
    std::vector<Semantic> provided; // varyings the vertex shader writes
    uint32_t depthSamplers = 0;      // bound texture is a depth format: sampled as depth2d
    uint32_t compareSamplers = 0;    // ... with hardware shadow comparison (D24S8 / D16 shadow maps)
    bool srgbWrite = false;          // D3DRS_SRGBWRITEENABLE: colour outputs encoded to sRGB (blending then happens on the
                                     // encoded values, as on D3D9-era hardware)
    bool alphaTest = false;          // D3DRS_ALPHATESTENABLE && D3DRS_ALPHAFUNC != D3DCMP_ALWAYS
};

// common preamble prepended once when batching multiple translated functions (unitId >= 0) into one MTLLibrary
std::string MslPreamble();

// translates to an MSL source with entry point "main0" (when unitId < 0) or preamble-free "fn_<unitId>" (when >= 0).
// Returns false (and info.error) when it can't.
bool TranslateVertexShader(const uint32_t *code, size_t words, const VertexVariant &v, std::string &msl,
                           ShaderInfo &info, int unitId = -1);
bool TranslatePixelShader(const uint32_t *code, size_t words, const PixelVariant &v, std::string &msl,
                          ShaderInfo &info, int unitId = -1);

// buffer slots shared with the draw code
enum : int
{
    kBufConstF = 0,   // float4 constants (ring buffer)
    kBufConstIB = 1,  // int4 i[16], int b[16]
    kBufDriver = 2,   // DriverUniforms
    kBufVertex0 = 16, // vertex streams 0..15 -> buffers 16..31 (Metal allows 31)
};

// per-draw values the translated shaders read (buffer kBufDriver)
struct DriverUniforms
{
    float halfPixel[2]; // vs: added to position.xy * w (D3D9 pixel centres)
    float alphaRef;     // ps: alpha test reference (0..1)
    int alphaFunc;      // ps: D3DCMPFUNC, 8 = always (no test)
};
} // namespace bo1mtl
