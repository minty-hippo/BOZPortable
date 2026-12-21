// built-in shaders for fixed-function draws (hand-assembled Direct3D 9 shader model 3 bytecode)
#pragma once
#include <cstdint>
namespace bo1vk::ff
{
// dcl usage tokens
constexpr uint32_t kDcl = 0x0200001F;
constexpr uint32_t kPos = 0x80000000, kColor = 0x8000000A, kTex = 0x80000005;
// vs_3_0: o0 = v0 * [c0..c3] (rows are the matrix's columns), o1 = vertex colour (v1) or c4, o2 = v2
static const uint32_t kVsColor[] = {
    0xFFFE0300,
    kDcl, kPos, 0x900F0000,   // dcl_position v0
    kDcl, kColor, 0x900F0001, // dcl_color v1
    kDcl, kTex, 0x900F0002,   // dcl_texcoord v2
    kDcl, kPos, 0xE00F0000,   // dcl_position o0
    kDcl, kColor, 0xE00F0001, // dcl_color o1
    kDcl, kTex, 0xE00F0002,   // dcl_texcoord o2
    0x03000009, 0xE0010000, 0x90E40000, 0xA0E40000, // dp4 o0.x, v0, c0
    0x03000009, 0xE0020000, 0x90E40000, 0xA0E40001, // dp4 o0.y, v0, c1
    0x03000009, 0xE0040000, 0x90E40000, 0xA0E40002, // dp4 o0.z, v0, c2
    0x03000009, 0xE0080000, 0x90E40000, 0xA0E40003, // dp4 o0.w, v0, c3
    0x02000001, 0xE00F0001, 0x90E40001,             // mov o1, v1
    0x02000001, 0xE00F0002, 0x90E40002,             // mov o2, v2
    0x0000FFFF,
};
static const uint32_t kVsNoColor[] = {
    0xFFFE0300,
    kDcl, kPos, 0x900F0000,
    kDcl, kTex, 0x900F0002,
    kDcl, kPos, 0xE00F0000,
    kDcl, kColor, 0xE00F0001,
    kDcl, kTex, 0xE00F0002,
    0x03000009, 0xE0010000, 0x90E40000, 0xA0E40000,
    0x03000009, 0xE0020000, 0x90E40000, 0xA0E40001,
    0x03000009, 0xE0040000, 0x90E40000, 0xA0E40002,
    0x03000009, 0xE0080000, 0x90E40000, 0xA0E40003,
    0x02000001, 0xE00F0001, 0xA0E40004,             // mov o1, c4 (white)
    0x02000001, 0xE00F0002, 0x90E40002,
    0x0000FFFF,
};
// ps_3_0: colour; texture; texture x colour
static const uint32_t kPsColor[] = {
    0xFFFF0300,
    kDcl, kColor, 0x900F0000,             // dcl_color v0
    0x02000001, 0x800F0800, 0x90E40000,   // mov oC0, v0
    0x0000FFFF,
};
static const uint32_t kPsTex[] = {
    0xFFFF0300,
    kDcl, kTex, 0x900F0001,               // dcl_texcoord v1
    kDcl, 0x90000000, 0xA00F0800,         // dcl_2d s0
    0x03000042, 0x800F0800, 0x90E40001, 0xA0E40800, // texld oC0, v1, s0
    0x0000FFFF,
};
static const uint32_t kPsTexColor[] = {
    0xFFFF0300,
    kDcl, kColor, 0x900F0000,
    kDcl, kTex, 0x900F0001,
    kDcl, 0x90000000, 0xA00F0800,
    0x03000042, 0x800F0000, 0x90E40001, 0xA0E40800, // texld r0, v1, s0
    0x03000005, 0x800F0800, 0x80E40000, 0x90E40000, // mul oC0, r0, v0
    0x0000FFFF,
};
} // namespace bo1vk::ff
