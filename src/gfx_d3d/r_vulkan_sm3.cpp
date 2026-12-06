#include "r_vulkan_sm3.h"

#include <cstdio>
#include <sstream>
#include <unordered_set>

namespace
{
    // D3D9 shader token bitfields
    constexpr uint32_t kOpcodeMask = 0x0000FFFFu;
    constexpr uint32_t kInstLengthShift = 24;
    constexpr uint32_t kInstLengthMask = 0x0F000000u;
    constexpr uint32_t kRegTypeMask1 = 0x70000000u;
    constexpr uint32_t kRegTypeShift1 = 28;
    constexpr uint32_t kRegTypeMask2 = 0x00001800u;
    constexpr uint32_t kRegTypeShift2 = 8;
    constexpr uint32_t kRegNumMask = 0x000007FFu;
    constexpr uint32_t kWriteMaskMask = 0x000F0000u;
    constexpr uint32_t kWriteMaskShift = 16;
    constexpr uint32_t kDstModMask = 0x00F00000u;
    constexpr uint32_t kDstModShift = 20;
    constexpr uint32_t kSrcSwizzleMask = 0x00FF0000u;
    constexpr uint32_t kSrcSwizzleShift = 16;
    constexpr uint32_t kSrcModMask = 0x0F000000u;
    constexpr uint32_t kSrcModShift = 24;

    uint32_t GetRegType(uint32_t token)
    {
        return ((token & kRegTypeMask1) >> kRegTypeShift1) | ((token & kRegTypeMask2) >> kRegTypeShift2);
    }

    std::string FormatWriteMask(uint32_t token)
    {
        const uint32_t mask = (token & kWriteMaskMask) >> kWriteMaskShift;
        if (mask == 0 || mask == 0xF)
            return "";
        std::string s = ".";
        if (mask & 1) s += 'x';
        if (mask & 2) s += 'y';
        if (mask & 4) s += 'z';
        if (mask & 8) s += 'w';
        return s;
    }

    int WriteMaskCount(uint32_t token)
    {
        const uint32_t mask = (token & kWriteMaskMask) >> kWriteMaskShift;
        if (mask == 0 || mask == 0xF)
            return 4;
        int c = 0;
        for (int i = 0; i < 4; ++i)
            if (mask & (1u << i))
                ++c;
        return c;
    }

    std::string FormatSwizzle(uint32_t token, const std::string &maskStr)
    {
        static const char kComp[4] = { 'x', 'y', 'z', 'w' };
        const uint32_t swiz = (token & kSrcSwizzleMask) >> kSrcSwizzleShift;
        char full[5] = {
            kComp[(swiz >> 0) & 3],
            kComp[(swiz >> 2) & 3],
            kComp[(swiz >> 4) & 3],
            kComp[(swiz >> 6) & 3],
            0
        };
        if (maskStr.empty())
            return (std::string(full) == "xyzw") ? "" : std::string(".") + full;

        std::string out = ".";
        for (size_t i = 1; i < maskStr.size(); ++i)
        {
            const char ch = maskStr[i];
            int idx = (ch == 'x') ? 0 : (ch == 'y') ? 1 : (ch == 'z') ? 2 : 3;
            out += full[idx];
        }
        return out;
    }

    struct RegTracker
    {
        std::unordered_set<uint32_t> temps;
        std::unordered_set<uint32_t> inputs;
        std::unordered_set<uint32_t> outputs;
        std::unordered_set<uint32_t> texcoords;
        std::unordered_set<uint32_t> colors;
        std::unordered_set<uint32_t> samplers;
        std::unordered_set<uint32_t> defConsts;
    };

    std::string FormatRegName(uint32_t token, bool isPixel, uint32_t majorVer, RegTracker &trk)
    {
        const uint32_t rt = GetRegType(token);
        const uint32_t rn = token & kRegNumMask;
        char buf[32];
        switch (rt)
        {
        case 0: // TEMP rN
            trk.temps.insert(rn);
            std::snprintf(buf, sizeof(buf), "r%u", rn);
            return buf;
        case 1: // INPUT vN
            trk.inputs.insert(rn);
            std::snprintf(buf, sizeof(buf), "v%u", rn);
            return buf;
        case 2: // CONST cN
            if (trk.defConsts.count(rn))
                std::snprintf(buf, sizeof(buf), "lc%u", rn);
            else
                std::snprintf(buf, sizeof(buf), "ubo.c[%u]", rn);
            return buf;
        case 3: // ADDR (VS) / TEXTURE (PS)
            if (isPixel)
            {
                trk.texcoords.insert(rn);
                std::snprintf(buf, sizeof(buf), "t%u", rn);
            }
            else
            {
                trk.temps.insert(rn + 64u);
                std::snprintf(buf, sizeof(buf), "a%u", rn);
            }
            return buf;
        case 4: // RASTOUT (oPos/oFog/oPts)
            if (rn == 0) return "gl_Position";
            trk.outputs.insert(14u + rn);
            std::snprintf(buf, sizeof(buf), "oRast%u", rn);
            return buf;
        case 5: // ATTROUT (oD0/oD1)
            trk.colors.insert(rn);
            std::snprintf(buf, sizeof(buf), "oD%u", rn);
            return buf;
        case 6: // TEXCRDOUT / OUTPUT oN
            if (!isPixel && majorVer < 3)
            {
                trk.texcoords.insert(rn);
                std::snprintf(buf, sizeof(buf), "oT%u", rn);
            }
            else
            {
                trk.outputs.insert(rn);
                std::snprintf(buf, sizeof(buf), "o%u", rn);
            }
            return buf;
        case 8: // COLOROUT oCN
            std::snprintf(buf, sizeof(buf), "oC%u", rn);
            return buf;
        case 9: // DEPTHOUT oDepth
            return "gl_FragDepth";
        case 10: // SAMPLER sN
            trk.samplers.insert(rn);
            std::snprintf(buf, sizeof(buf), "s%u", rn);
            return buf;
        default:
            trk.temps.insert(rn);
            std::snprintf(buf, sizeof(buf), "r%u", rn);
            return buf;
        }
    }

    std::string FormatSrc(uint32_t token, bool isPixel, uint32_t majorVer, const std::string &dstMask, RegTracker &trk)
    {
        std::string base = FormatRegName(token, isPixel, majorVer, trk) + FormatSwizzle(token, dstMask);
        const uint32_t mod = (token & kSrcModMask) >> kSrcModShift;
        if (mod == 1) return "(-" + base + ")";
        if (mod == 11) return "abs(" + base + ")";
        if (mod == 12) return "(-abs(" + base + "))";
        if (mod == 2) return "(1.0 - " + base + ")";
        return base;
    }

    std::string VecType(int n)
    {
        if (n == 1) return "float";
        if (n == 2) return "vec2";
        if (n == 3) return "vec3";
        return "vec4";
    }
}

bool R_Vk_TranslateSM3ToGLSL(const uint32_t *bytecode, std::string &outGlsl, bool &outIsPixelShader)
{
    if (!bytecode)
        return false;

    const uint32_t ver = bytecode[0];
    const uint32_t type = (ver >> 16) & 0xFFFFu;
    const uint32_t majorVer = (ver >> 8) & 0xFFu;
    if (type != 0xFFFFu && type != 0xFFFEu)
        return false;

    outIsPixelShader = (type == 0xFFFFu);
    RegTracker trk;
    std::ostringstream body;

    size_t idx = 1;
    while (idx < 65536)
    {
        const uint32_t tok = bytecode[idx++];
        const uint32_t op = tok & kOpcodeMask;
        if (op == 0xFFFFu) // D3DSIO_END
            break;

        if (op == 0xFFFEu) // D3DSIO_COMMENT
        {
            const uint32_t commentDwords = (tok >> 16) & 0x7FFFu;
            idx += commentDwords;
            continue;
        }

        uint32_t instLen = (tok & kInstLengthMask) >> kInstLengthShift;
        if (instLen == 0 && op != 0x001Fu && op != 0x0051u && op != 0x001Cu && op != 0x001Eu && op != 0x001Au)
        {
            // Fallback parameter counts for SM1.x
            if (op == 0x0001u) instLen = 2; // mov
            else if (op == 0x0002u || op == 0x0003u || op == 0x0005u || op == 0x0008u || op == 0x0009u) instLen = 3;
            else if (op == 0x0004u || op == 0x0012u) instLen = 4;
        }

        if (op == 0x0051u) // D3DSIO_DEF
        {
            const uint32_t dst = bytecode[idx];
            const uint32_t rn = dst & kRegNumMask;
            const float *f = reinterpret_cast<const float *>(&bytecode[idx + 1]);
            trk.defConsts.insert(rn);
            body << "    vec4 lc" << rn << " = vec4(" << f[0] << ", " << f[1] << ", " << f[2] << ", " << f[3] << ");\n";
            idx += 5;
            continue;
        }

        if (op == 0x001Fu) // D3DSIO_DCL
        {
            const uint32_t dclInfo = bytecode[idx];
            const uint32_t regTok = bytecode[idx + 1];
            FormatRegName(regTok, outIsPixelShader, majorVer, trk);
            (void)dclInfo;
            idx += (instLen >= 2) ? instLen : 2;
            continue;
        }

        if (instLen == 0)
            continue;

        const uint32_t *args = &bytecode[idx];
        idx += instLen;

        const uint32_t dstTok = args[0];
        const std::string mask = FormatWriteMask(dstTok);
        const int nComp = WriteMaskCount(dstTok);
        const std::string vt = VecType(nComp);
        const std::string dst = FormatRegName(dstTok, outIsPixelShader, majorVer, trk) + mask;
        const bool sat = (((dstTok & kDstModMask) >> kDstModShift) & 1u) != 0;

        auto emitAssign = [&](const std::string &expr) {
            if (sat)
                body << "    " << dst << " = clamp(" << expr << ", 0.0, 1.0);\n";
            else
                body << "    " << dst << " = " << expr << ";\n";
        };

        switch (op)
        {
        case 0x0001u: // mov
            emitAssign(FormatSrc(args[1], outIsPixelShader, majorVer, mask, trk));
            break;
        case 0x0002u: // add
            emitAssign(FormatSrc(args[1], outIsPixelShader, majorVer, mask, trk) + " + " +
                       FormatSrc(args[2], outIsPixelShader, majorVer, mask, trk));
            break;
        case 0x0003u: // sub
            emitAssign(FormatSrc(args[1], outIsPixelShader, majorVer, mask, trk) + " - " +
                       FormatSrc(args[2], outIsPixelShader, majorVer, mask, trk));
            break;
        case 0x0004u: // mad
            emitAssign(FormatSrc(args[1], outIsPixelShader, majorVer, mask, trk) + " * " +
                       FormatSrc(args[2], outIsPixelShader, majorVer, mask, trk) + " + " +
                       FormatSrc(args[3], outIsPixelShader, majorVer, mask, trk));
            break;
        case 0x0005u: // mul
            emitAssign(FormatSrc(args[1], outIsPixelShader, majorVer, mask, trk) + " * " +
                       FormatSrc(args[2], outIsPixelShader, majorVer, mask, trk));
            break;
        case 0x0006u: // rcp
            emitAssign("1.0 / " + FormatSrc(args[1], outIsPixelShader, majorVer, mask, trk));
            break;
        case 0x0007u: // rsq
            emitAssign("inversesqrt(" + FormatSrc(args[1], outIsPixelShader, majorVer, mask, trk) + ")");
            break;
        case 0x0008u: // dp3
            emitAssign(vt + "(dot(" + FormatSrc(args[1], outIsPixelShader, majorVer, ".xyz", trk) + ", " +
                       FormatSrc(args[2], outIsPixelShader, majorVer, ".xyz", trk) + "))");
            break;
        case 0x0009u: // dp4
            emitAssign(vt + "(dot(" + FormatSrc(args[1], outIsPixelShader, majorVer, "", trk) + ", " +
                       FormatSrc(args[2], outIsPixelShader, majorVer, "", trk) + "))");
            break;
        case 0x000Au: // min
            emitAssign("min(" + FormatSrc(args[1], outIsPixelShader, majorVer, mask, trk) + ", " +
                       FormatSrc(args[2], outIsPixelShader, majorVer, mask, trk) + ")");
            break;
        case 0x000Bu: // max
            emitAssign("max(" + FormatSrc(args[1], outIsPixelShader, majorVer, mask, trk) + ", " +
                       FormatSrc(args[2], outIsPixelShader, majorVer, mask, trk) + ")");
            break;
        case 0x000Cu: // slt
        {
            const std::string a = FormatSrc(args[1], outIsPixelShader, majorVer, mask, trk);
            const std::string b = FormatSrc(args[2], outIsPixelShader, majorVer, mask, trk);
            emitAssign(nComp == 1 ? ("float(" + a + " < " + b + ")") : (vt + "(lessThan(" + a + ", " + b + "))"));
            break;
        }
        case 0x000Du: // sge
        {
            const std::string a = FormatSrc(args[1], outIsPixelShader, majorVer, mask, trk);
            const std::string b = FormatSrc(args[2], outIsPixelShader, majorVer, mask, trk);
            emitAssign(nComp == 1 ? ("float(" + a + " >= " + b + ")") : (vt + "(greaterThanEqual(" + a + ", " + b + "))"));
            break;
        }
        case 0x000Eu: // exp
            emitAssign("exp2(" + FormatSrc(args[1], outIsPixelShader, majorVer, mask, trk) + ")");
            break;
        case 0x000Fu: // log
            emitAssign("log2(abs(" + FormatSrc(args[1], outIsPixelShader, majorVer, mask, trk) + "))");
            break;
        case 0x0012u: // lrp
            emitAssign("mix(" + FormatSrc(args[3], outIsPixelShader, majorVer, mask, trk) + ", " +
                       FormatSrc(args[2], outIsPixelShader, majorVer, mask, trk) + ", " +
                       FormatSrc(args[1], outIsPixelShader, majorVer, mask, trk) + ")");
            break;
        case 0x0013u: // frc
            emitAssign("fract(" + FormatSrc(args[1], outIsPixelShader, majorVer, mask, trk) + ")");
            break;
        case 0x0020u: // pow
            emitAssign("pow(abs(" + FormatSrc(args[1], outIsPixelShader, majorVer, mask, trk) + "), " +
                       FormatSrc(args[2], outIsPixelShader, majorVer, mask, trk) + ")");
            break;
        case 0x0021u: // crs
            emitAssign("vec4(cross(" + FormatSrc(args[1], outIsPixelShader, majorVer, ".xyz", trk) + ", " +
                       FormatSrc(args[2], outIsPixelShader, majorVer, ".xyz", trk) + "), 1.0)" + mask);
            break;
        case 0x0023u: // abs
            emitAssign("abs(" + FormatSrc(args[1], outIsPixelShader, majorVer, mask, trk) + ")");
            break;
        case 0x0024u: // nrm
            emitAssign("normalize(" + FormatSrc(args[1], outIsPixelShader, majorVer, mask, trk) + ")");
            break;
        case 0x0025u: // sincos
            emitAssign("vec4(cos(" + FormatSrc(args[1], outIsPixelShader, majorVer, ".x", trk) + "), sin(" +
                       FormatSrc(args[1], outIsPixelShader, majorVer, ".x", trk) + "), 0.0, 1.0)" + mask);
            break;
        case 0x0041u: // texkill
            body << "    if (any(lessThan(" << FormatRegName(dstTok, outIsPixelShader, majorVer, trk) << ".xyz, vec3(0.0)))) discard;\n";
            break;
        case 0x0042u: // texld
        {
            const uint32_t samp = args[2] & kRegNumMask;
            trk.samplers.insert(samp);
            emitAssign("texture(s" + std::to_string(samp) + ", " +
                       FormatSrc(args[1], outIsPixelShader, majorVer, ".xy", trk) + ")" + mask);
            break;
        }
        case 0x0056u: // dsx
            emitAssign("dFdx(" + FormatSrc(args[1], outIsPixelShader, majorVer, mask, trk) + ")");
            break;
        case 0x0057u: // dsy
            emitAssign("dFdy(" + FormatSrc(args[1], outIsPixelShader, majorVer, mask, trk) + ")");
            break;
        case 0x0058u: // cmp
        {
            const std::string c = FormatSrc(args[1], outIsPixelShader, majorVer, mask, trk);
            const std::string t = FormatSrc(args[2], outIsPixelShader, majorVer, mask, trk);
            const std::string f = FormatSrc(args[3], outIsPixelShader, majorVer, mask, trk);
            emitAssign(nComp == 1
                ? ("mix(" + f + ", " + t + ", " + c + " >= 0.0)")
                : ("mix(" + f + ", " + t + ", greaterThanEqual(" + c + ", " + vt + "(0.0)))"));
            break;
        }
        case 0x0059u: // dp2add
            emitAssign(vt + "(dot(" + FormatSrc(args[1], outIsPixelShader, majorVer, ".xy", trk) + ", " +
                       FormatSrc(args[2], outIsPixelShader, majorVer, ".xy", trk) + ") + " +
                       FormatSrc(args[3], outIsPixelShader, majorVer, ".x", trk) + ")");
            break;
        case 0x005Fu: // texldl
        {
            const uint32_t samp = args[2] & kRegNumMask;
            trk.samplers.insert(samp);
            emitAssign("textureLod(s" + std::to_string(samp) + ", " +
                       FormatSrc(args[1], outIsPixelShader, majorVer, ".xy", trk) + ", " +
                       FormatSrc(args[1], outIsPixelShader, majorVer, ".w", trk) + ")" + mask);
            break;
        }
        default:
            body << "    // unhandled SM3 op 0x" << std::hex << op << std::dec << "\n";
            break;
        }
    }

    std::ostringstream glsl;
    glsl << "#version 450\n\n";
    glsl << "layout(set = 0, binding = 0) uniform Constants {\n"
         << "    vec4 c[256];\n"
         << "} ubo;\n\n";

    for (uint32_t s : trk.samplers)
        glsl << "layout(set = 0, binding = " << (1 + s) << ") uniform sampler2D s" << s << ";\n";
    if (!trk.samplers.empty())
        glsl << "\n";

    for (uint32_t inIdx : trk.inputs)
        glsl << "layout(location = " << inIdx << ") in vec4 v" << inIdx << ";\n";
    if (outIsPixelShader)
    {
        for (uint32_t tIdx : trk.texcoords)
            glsl << "layout(location = " << (8 + tIdx) << ") in vec4 t" << tIdx << ";\n";
        glsl << "layout(location = 0) out vec4 oC0;\n";
    }
    else
    {
        for (uint32_t outIdx : trk.outputs)
            glsl << "layout(location = " << outIdx << ") out vec4 o" << outIdx << ";\n";
        for (uint32_t tIdx : trk.texcoords)
            glsl << "layout(location = " << (8 + tIdx) << ") out vec4 oT" << tIdx << ";\n";
        for (uint32_t cIdx : trk.colors)
            glsl << "layout(location = " << (16 + cIdx) << ") out vec4 oD" << cIdx << ";\n";
    }

    glsl << "\nvoid main() {\n";
    for (uint32_t t : trk.temps)
    {
        if (t >= 64u)
            glsl << "    vec4 a" << (t - 64u) << " = vec4(0.0);\n";
        else
            glsl << "    vec4 r" << t << " = vec4(0.0);\n";
    }
    glsl << body.str();
    glsl << "}\n";

    outGlsl = glsl.str();
    return true;
}
