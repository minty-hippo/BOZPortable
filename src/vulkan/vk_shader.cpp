// BOZportable native Vulkan renderer: Direct3D 9 shader bytecode -> Vulkan GLSL (see vk_shader.h). A copy of the Metal
// renderer's translator front end (src/metal/mtl_shader.cpp: parser, analysis) with a GLSL back end.
//
// Each D3D9 register becomes a float4 local (r#, v#, o#, oC#), constants are read from a float4 buffer (c[n], with
// a0 / aL relative addressing), and every instruction becomes one statement on float4 values with the source
// swizzles / modifiers and the destination write mask applied. Control flow (if / rep / loop / break / call) maps
// to structured C++ control flow; subroutines are inlined.
#include "vk_shader.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>

namespace bo1vk
{
namespace
{
enum RegType
{
    REG_TEMP = 0,
    REG_INPUT = 1,
    REG_CONST = 2,
    REG_ADDR = 3, // vs: a0; ps: t# (TEXTURE)
    REG_RASTOUT = 4,
    REG_ATTROUT = 5,
    REG_OUTPUT = 6, // vs2: oT#; vs3: o#
    REG_CONSTINT = 7,
    REG_COLOROUT = 8,
    REG_DEPTHOUT = 9,
    REG_SAMPLER = 10,
    REG_CONST2 = 11,
    REG_CONST3 = 12,
    REG_CONST4 = 13,
    REG_CONSTBOOL = 14,
    REG_LOOP = 15,
    REG_TEMPFLOAT16 = 16,
    REG_MISCTYPE = 17,
    REG_LABEL = 18,
    REG_PREDICATE = 19,
};

enum Op
{
    OP_NOP = 0, OP_MOV, OP_ADD, OP_SUB, OP_MAD, OP_MUL, OP_RCP, OP_RSQ, OP_DP3, OP_DP4, OP_MIN, OP_MAX, OP_SLT, OP_SGE,
    OP_EXP, OP_LOG, OP_LIT, OP_DST, OP_LRP, OP_FRC, OP_M4x4, OP_M4x3, OP_M3x4, OP_M3x3, OP_M3x2, OP_CALL, OP_CALLNZ,
    OP_LOOP, OP_RET, OP_ENDLOOP, OP_LABEL, OP_DCL, OP_POW, OP_CRS, OP_SGN, OP_ABS, OP_NRM, OP_SINCOS, OP_REP, OP_ENDREP,
    OP_IF, OP_IFC, OP_ELSE, OP_ENDIF, OP_BREAK, OP_BREAKC, OP_MOVA, OP_DEFB, OP_DEFI,
    OP_TEXCOORD = 64, OP_TEXKILL = 65, OP_TEX = 66,
    OP_EXPP = 78, OP_LOGP = 79, OP_CND = 80, OP_DEF = 81,
    OP_CMP = 88, OP_BEM = 89, OP_DP2ADD = 90, OP_DSX = 91, OP_DSY = 92, OP_TEXLDD = 93, OP_SETP = 94, OP_TEXLDL = 95,
    OP_BREAKP = 96,
    OP_PHASE = 0xFFFD, OP_COMMENT = 0xFFFE, OP_END = 0xFFFF,
};

struct Param
{
    uint32_t tok = 0;
    uint32_t rel = 0; // relative-addressing register token (SM3 / vs2), 0 = none
    bool hasRel = false;
    int type() const { return (int)(((tok >> 28) & 7) | ((tok >> 8) & 0x18)); }
    int num() const { return (int)(tok & 0x7FF); }
    int relative() const { return (tok >> 13) & 1; }
    uint32_t mask() const { return (tok >> 16) & 0xF; }
    int resultMod() const { return (tok >> 20) & 0xF; }
    int srcMod() const { return (tok >> 24) & 0xF; }
    uint32_t swizzle() const { return (tok >> 16) & 0xFF; }
};

struct Instr
{
    int op = 0;
    int ctrl = 0;
    bool predicated = false;
    bool hasDst = false;
    Param dst;
    Param pred;
    Param src[4];
    int nsrc = 0;
    uint32_t dcl = 0;     // dcl: the usage / sampler-type token
    uint32_t imm[4] = {}; // def / defi / defb values
};

bool OpHasDst(int op)
{
    switch (op)
    {
    case OP_NOP: case OP_CALL: case OP_CALLNZ: case OP_LOOP: case OP_RET: case OP_ENDLOOP: case OP_LABEL: case OP_REP:
    case OP_ENDREP: case OP_IF: case OP_IFC: case OP_ELSE: case OP_ENDIF: case OP_BREAK: case OP_BREAKC:
    case OP_TEXKILL: case OP_BREAKP: case OP_PHASE:
        return false;
    default:
        return true;
    }
}

struct Program
{
    bool pixel = false;
    int major = 0, minor = 0;
    std::vector<Instr> instrs;
    std::string error;
};

bool Parse(const uint32_t *code, size_t words, Program &prog)
{
    if (!code || words < 2)
    {
        prog.error = "empty shader";
        return false;
    }
    const uint32_t ver = code[0];
    if ((ver >> 16) == 0xFFFF)
        prog.pixel = true;
    else if ((ver >> 16) == 0xFFFE)
        prog.pixel = false;
    else
    {
        prog.error = "not a shader";
        return false;
    }
    prog.major = (ver >> 8) & 0xFF;
    prog.minor = ver & 0xFF;
    if (prog.major < 2)
    {
        prog.error = "shader model 1 is not supported";
        return false;
    }
    size_t i = 1;
    while (i < words)
    {
        const uint32_t tok = code[i];
        const int op = (int)(tok & 0xFFFF);
        if (op == OP_END)
            return true;
        if (op == OP_COMMENT)
        {
            i += 1 + ((tok >> 16) & 0x7FFF);
            continue;
        }
        const size_t len = (tok >> 24) & 0xF;
        const size_t next = i + 1 + len;
        if (next > words)
        {
            prog.error = "truncated instruction";
            return false;
        }
        Instr in;
        in.op = op;
        in.ctrl = (int)((tok >> 16) & 0xFF);
        in.predicated = (tok >> 28) & 1;
        size_t p = i + 1;
        auto readParam = [&](Param &pr) {
            if (p >= next)
                return false;
            pr.tok = code[p++];
            if (pr.relative() && p < next && (prog.major >= 3 || !prog.pixel))
            {
                // SM3 and vs_2_x carry the address register in a token of its own
                if (code[p] & 0x80000000u)
                {
                    pr.rel = code[p++];
                    pr.hasRel = true;
                }
            }
            return true;
        };
        if (op == OP_DCL)
        {
            in.dcl = code[p++];
            in.hasDst = readParam(in.dst);
        }
        else if (op == OP_DEF || op == OP_DEFI)
        {
            in.hasDst = readParam(in.dst);
            for (int k = 0; k < 4 && p < next; ++k)
                in.imm[k] = code[p++];
        }
        else if (op == OP_DEFB)
        {
            in.hasDst = readParam(in.dst);
            if (p < next)
                in.imm[0] = code[p++];
        }
        else
        {
            if (OpHasDst(op))
                in.hasDst = readParam(in.dst);
            if (in.predicated)
                readParam(in.pred);
            while (p < next && in.nsrc < 4)
                readParam(in.src[in.nsrc++]);
        }
        prog.instrs.push_back(in);
        i = next;
    }
    return true;
}

const char *kComp = "xyzw";

std::string Fmt(const char *f, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, f);
    vsnprintf(buf, sizeof(buf), f, ap);
    va_end(ap);
    return buf;
}

std::string SemName(Semantic s)
{
    return Fmt("s%d_%d", s.usage, s.index);
}

enum Usage
{
    U_POSITION = 0,
    U_PSIZE = 4,
    U_TEXCOORD = 5,
    U_COLOR = 10,
    U_FOG = 11,
};

std::string MaskStr(uint32_t mask)
{
    std::string s;
    for (int k = 0; k < 4; ++k)
        if (mask & (1u << k))
            s += kComp[k];
    return s;
}

std::string FloatLit(uint32_t bits)
{
    float f;
    memcpy(&f, &bits, 4);
    if (f != f || f - f != 0.0f) // nan / inf: exact bits
        return Fmt("uintBitsToFloat(0x%08xu)", bits);
    char buf[64];
    snprintf(buf, sizeof(buf), "%.9g", f);
    std::string s = buf;
    if (s.find_first_of(".eE") == std::string::npos)
        s += ".0";
    return s;
}

// ---------------------------------------------------------------------------------------------------------------------
class Translator
{
  public:
    Translator(Program &p, ShaderInfo &info) : m_p(p), m_info(info) {}

    // analysis shared by both stages
    void Analyze()
    {
        m_info.pixel = m_p.pixel;
        m_info.major = m_p.major;
        m_info.minor = m_p.minor;
        const int maxF = m_p.pixel ? 223 : 255;
        for (const Instr &in : m_p.instrs)
        {
            if (in.op == OP_DCL)
            {
                const Param &d = in.dst;
                if (d.type() == REG_SAMPLER)
                {
                    const int st = (int)((in.dcl >> 27) & 0xF);
                    if (d.num() < 16)
                    {
                        m_info.samplerType[d.num()] = st;
                        m_info.samplersUsed |= 1u << d.num();
                    }
                }
                else
                {
                    Semantic s;
                    s.usage = (uint8_t)(in.dcl & 0x1F);
                    s.index = (uint8_t)((in.dcl >> 16) & 0xF);
                    if (!m_p.pixel && d.type() == REG_INPUT)
                        m_info.inputs.push_back({ d.num(), s });
                    else if (!m_p.pixel && d.type() == REG_OUTPUT)
                    {
                        m_dclOut.push_back({ d.num(), s, d.mask() });
                        if (s.usage == U_PSIZE)
                            m_info.writesPointSize = true;
                        else if (!(s.usage == U_POSITION && s.index == 0))
                            AddVarying(s);
                    }
                    else if (m_p.pixel && d.type() == REG_INPUT)
                    {
                        if (m_p.major >= 3)
                        {
                            m_dclIn.push_back({ d.num(), s, d.mask() });
                            AddVarying(s);
                        }
                        else
                        {
                            Semantic c{ U_COLOR, (uint8_t)d.num() };
                            m_dclIn.push_back({ d.num(), c, 0xF });
                            AddVarying(c);
                        }
                    }
                    else if (m_p.pixel && d.type() == REG_ADDR) // ps2 t#
                    {
                        Semantic t{ U_TEXCOORD, (uint8_t)d.num() };
                        m_dclTex.push_back({ d.num(), t, 0xF });
                        AddVarying(t);
                    }
                    else if (m_p.pixel && d.type() == REG_MISCTYPE)
                    {
                        if (d.num() == 0)
                            m_usesVPos = true;
                        else
                            m_usesVFace = true;
                    }
                }
                continue;
            }
            if (in.op == OP_DEF)
                m_defF[in.dst.num()] = in;
            else if (in.op == OP_DEFI)
                m_defI[in.dst.num()] = in;
            else if (in.op == OP_DEFB)
                m_defB[in.dst.num()] = in;
            auto scan = [&](const Param &p, bool dst) {
                const int t = p.type();
                if (t == REG_CONST || t == REG_CONST2 || t == REG_CONST3 || t == REG_CONST4)
                {
                    const int n = ConstIndex(p);
                    int hi = n;
                    if (in.op >= OP_M4x4 && in.op <= OP_M3x2 && &p == &in.src[1])
                        hi = n + (in.op == OP_M4x4 || in.op == OP_M3x4 ? 3 : in.op == OP_M3x2 ? 1 : 2);
                    if (p.relative())
                    {
                        hi = maxF;
                        m_usesRelConst = true;
                    }
                    if (hi > m_info.maxConstF)
                        m_info.maxConstF = std::min(hi, maxF);
                }
                else if (t == REG_CONSTINT || t == REG_CONSTBOOL)
                    m_info.usesIntOrBool = true;
                else if (t == REG_TEMP)
                    m_maxTemp = std::max(m_maxTemp, p.num());
                else if (dst && t == REG_COLOROUT)
                    m_info.colorOutputs |= 1u << p.num();
                else if (dst && t == REG_DEPTHOUT)
                    m_info.writesDepth = true;
                else if (!dst && t == REG_INPUT && !m_p.pixel)
                    m_maxInput = std::max(m_maxInput, p.num());
                else if (t == REG_ADDR && !m_p.pixel)
                    m_usesA0 = true;
                else if (t == REG_LOOP)
                    m_usesAL = true;
                else if (t == REG_PREDICATE)
                    m_usesP0 = true;
                else if (t == REG_MISCTYPE && !dst)
                {
                    if (p.num() == 0)
                        m_usesVPos = true;
                    else
                        m_usesVFace = true;
                }
                else if (!m_p.pixel && dst && (t == REG_RASTOUT || t == REG_ATTROUT || t == REG_OUTPUT))
                {
                    if (m_p.major < 3)
                    {
                        if (t == REG_RASTOUT && p.num() == 1)
                            AddVarying({ U_FOG, 0 });
                        else if (t == REG_RASTOUT && p.num() == 2)
                            m_info.writesPointSize = true;
                        else if (t == REG_ATTROUT)
                            AddVarying({ U_COLOR, (uint8_t)p.num() });
                        else if (t == REG_OUTPUT)
                            AddVarying({ U_TEXCOORD, (uint8_t)p.num() });
                    }
                    m_maxOut = std::max(m_maxOut, p.num());
                }
                if (p.hasRel)
                {
                    Param r;
                    r.tok = p.rel;
                    if (r.type() == REG_ADDR)
                        m_usesA0 = true;
                    else if (r.type() == REG_LOOP)
                        m_usesAL = true;
                }
            };
            if (in.hasDst)
                scan(in.dst, true);
            for (int k = 0; k < in.nsrc; ++k)
                scan(in.src[k], false);
            if (in.predicated)
                m_usesP0 = true;
        }
    }

    bool EmitVertex(const VertexVariant &v, std::string &out)
    {
        std::string s = Header(false);
        for (size_t k = 0; k < m_info.inputs.size(); ++k)
        {
            const int t = k < v.inputTypes.size() ? v.inputTypes[k] : -1;
            if (t < 0)
                continue;
            s += Fmt("layout(location = %d) in %s vin%d;\n", m_info.inputs[k].reg, AttrType(t), m_info.inputs[k].reg);
        }
        for (const Semantic &sem : m_info.varyings)
            s += Fmt("layout(location = %d) out vec4 %s;\n", VaryingLocation(sem), SemName(sem).c_str());
        if (v.fadeColor)
            s += "layout(location = 15) in vec4 vrFadeIn;\nlayout(location = 30) out float vrFade;\n";
        s += Uniforms(false);
        if (m_usesRelConst)
            s += RelConstFn();
        s += "void main()\n{\n";
        s += Locals();
        for (size_t k = 0; k < m_info.inputs.size(); ++k)
        {
            const int reg = m_info.inputs[k].reg;
            const int t = k < v.inputTypes.size() ? v.inputTypes[k] : -1;
            if (t < 0)
                s += Fmt("    vec4 v%d = vec4(0.0, 0.0, 0.0, 1.0);\n", reg);
            else
                s += Fmt("    vec4 v%d = %s;\n", reg, AttrConvert(t, Fmt("vin%d", reg)).c_str());
        }
        for (int k = 0; k <= m_maxInput; ++k)
        {
            bool declared = false;
            for (auto &in : m_info.inputs)
                declared |= in.reg == k;
            if (!declared)
                s += Fmt("    vec4 v%d = vec4(0.0);\n", k);
        }
        // (VR arm fade: the vertex colour's alpha carries the fade, read above for the dither; the material's own use
        // of the colour sees it whole, as the model has it)
        if (v.fadeColor)
            for (auto &in : m_info.inputs)
                if (in.sem.usage == U_COLOR && in.sem.index == 0)
                    s += Fmt("    v%d.w = 1.0;\n", in.reg);
        if (m_p.major >= 3)
            for (int k = 0; k <= std::max(m_maxOut, 11); ++k)
                s += Fmt("    precise vec4 o%d = vec4(0.0);\n", k);
        else
        {
            s += "    vec4 oPos = vec4(0.0), oFog = vec4(0.0), oPts = vec4(0.0);\n";
            s += "    vec4 oD0 = vec4(0.0), oD1 = vec4(0.0);\n";
            for (int k = 0; k < 8; ++k)
                s += Fmt("    vec4 oT%d = vec4(0.0);\n", k);
        }
        if (!Body(s))
            return false;
        std::string pos = "vec4(0.0, 0.0, 0.0, 1.0)";
        if (m_p.major >= 3)
        {
            for (auto &o : m_dclOut)
            {
                if (o.sem.usage == U_POSITION && o.sem.index == 0)
                    pos = Fmt("o%d", o.reg);
                else if (o.sem.usage == U_PSIZE)
                    s += Fmt("    gl_PointSize = o%d.x;\n", o.reg);
                else
                    s += Fmt("    %s = o%d;\n", SemName(o.sem).c_str(), o.reg);
            }
        }
        else
        {
            pos = "oPos";
            for (const Semantic &sem : m_info.varyings)
            {
                if (sem.usage == U_FOG)
                    s += Fmt("    %s = oFog.xxxx;\n", SemName(sem).c_str());
                else if (sem.usage == U_COLOR)
                    s += Fmt("    %s = oD%d;\n", SemName(sem).c_str(), sem.index);
                else if (sem.usage == U_TEXCOORD)
                    s += Fmt("    %s = oT%d;\n", SemName(sem).c_str(), sem.index);
            }
            if (m_info.writesPointSize)
                s += "    gl_PointSize = oPts.x;\n";
        }
        if (v.fadeColor)
            s += "    vrFade = vrFadeIn.w;\n";
        // D3D9 pixel centres (half a pixel off Vulkan's); the y flip is the viewport's (negative height)
        s += "    precise vec4 pos_ = " + pos + ";\n";
        s += "    pos_.xy += du.halfPixel * pos_.w;\n";
        s += "    gl_Position = pos_;\n}\n";
        out = s;
        return true;
    }

    bool EmitPixel(const PixelVariant &v, std::string &out)
    {
        m_depthSamplers = v.depthSamplers;
        m_compareSamplers = v.compareSamplers;
        ChooseRelaxedTemps();
        auto provided = [&](Semantic sem) {
            for (const Semantic &p : v.provided)
                if (p == sem)
                    return true;
            return false;
        };
        std::string s = Header(true);
        for (const Semantic &sem : m_info.varyings)
            if (provided(sem))
                s += Fmt("layout(location = %d) in vec4 %s;\n", VaryingLocation(sem), SemName(sem).c_str());
        bool anyColor = false;
        for (int k = 0; k < 4; ++k)
            if (m_info.colorOutputs & (1u << k))
            {
                s += Fmt("layout(location = %d) out vec4 c%d;\n", k, k);
                anyColor = true;
            }
        if (!anyColor && !m_info.writesDepth)
            s += "layout(location = 0) out vec4 c0;\n";
        if (v.fadeDither)
            s += "layout(location = 30) in float vrFade;\n";
        s += Uniforms(true);
        if (m_usesRelConst)
            s += RelConstFn();
        s += "void main()\n{\n";
        s += Locals();
        auto load = [&](const char *prefix, const std::vector<Dcl> &dcls, int maxReg) {
            for (int k = 0; k <= maxReg; ++k)
                s += Fmt("    vec4 %s%d = vec4(0.0);\n", prefix, k);
            for (const Dcl &d : dcls)
            {
                if (!provided(d.sem))
                    continue;
                std::string src = SemName(d.sem);
                if (m_p.major < 3 && d.sem.usage == U_COLOR)
                    src = "saturate(" + src + ")";
                const std::string m = MaskStr(d.mask ? d.mask : 0xF);
                s += Fmt("    %s%d.%s = %s.%s;\n", prefix, d.reg, m.c_str(), src.c_str(), m.c_str());
            }
        };
        int maxV = 9, maxT = 7;
        for (auto &d : m_dclIn)
            maxV = std::max(maxV, d.reg);
        load("v", m_dclIn, maxV);
        load("t", m_dclTex, maxT);
        if (m_usesVPos)
            s += "    vec4 vPos = vec4(gl_FragCoord.xy - 0.5, 0.0, 1.0);\n";
        if (m_usesVFace)
            s += "    vec4 vFace = vec4(gl_FrontFacing ? 1.0 : -1.0);\n";
        s += "    vec4 oC0 = vec4(0.0), oC1 = vec4(0.0), oC2 = vec4(0.0), oC3 = vec4(0.0);\n";
        s += "    vec4 oDepth = vec4(gl_FragCoord.z);\n";
        if (!Body(s))
            return false;
        if (v.alphaTest)
            s += "    if (du.alphaFunc != 8 && !AlphaPass(du.alphaFunc, oC0.w, du.alphaRef)) discard;\n";
        if (v.fadeDither)
        {
            // a 4x4 ordered dither: the fade's share of the pixels kept (a fade at the headset's resolution)
            s += "    {\n"
                 "        const float bayer[16] = float[16](0.0, 8.0, 2.0, 10.0, 12.0, 4.0, 14.0, 6.0, 3.0, 11.0, 1.0, 9.0,"
                 " 15.0, 7.0, 13.0, 5.0);\n"
                 "        ivec2 q = ivec2(gl_FragCoord.xy) & 3;\n"
                 "        if (vrFade < (bayer[q.y * 4 + q.x] + 0.5) / 16.0) discard;\n"
                 "    }\n";
        }
        if (v.srgbWrite)
            for (int k = 0; k < 4; ++k)
                s += Fmt("    oC%d.xyz = d3dSrgb(oC%d.xyz);\n", k, k);
        for (int k = 0; k < 4; ++k)
            if (m_info.colorOutputs & (1u << k))
                s += Fmt("    c%d = oC%d;\n", k, k);
        if (!anyColor && !m_info.writesDepth)
            s += "    c0 = oC0;\n";
        if (m_info.writesDepth)
            s += "    gl_FragDepth = oDepth.x;\n";
        s += "}\n";
        out = s;
        return true;
    }

  private:
    struct Dcl
    {
        int reg;
        Semantic sem;
        uint32_t mask;
    };

    void AddVarying(Semantic s)
    {
        for (const Semantic &e : m_info.varyings)
            if (e == s)
                return;
        m_info.varyings.push_back(s);
    }

    static int ConstIndex(const Param &p)
    {
        switch (p.type())
        {
        case REG_CONST2: return p.num() + 2048;
        case REG_CONST3: return p.num() + 4096;
        case REG_CONST4: return p.num() + 6144;
        default: return p.num();
        }
    }


    // GLSL 450 for Vulkan. The instruction code is written with the HLSL / MSL type names (float4 ...) the Metal
    // translator uses; the macros map them.
    static std::string Header(bool pixel)
    {
        std::string s = "#version 450\n";
        // a depth prepass and the lit pass draw the same geometry with different shaders and test depth for EQUAL:
        // the position must come out bit-identical, as Direct3D 9 drivers guarantee
        if (!pixel)
            s += "invariant gl_Position;\n";
        s += "#define float4 vec4\n#define float3 vec3\n#define float2 vec2\n#define int4 ivec4\n#define int2 ivec2\n"
             "#define uint4 uvec4\n#define bool4 bvec4\n#define FLT_MAX 3.402823466e+38\n";
        s += "float saturate(float x) { return clamp(x, 0.0, 1.0); }\n"
             "vec2 saturate(vec2 x) { return clamp(x, 0.0, 1.0); }\n"
             "vec3 saturate(vec3 x) { return clamp(x, 0.0, 1.0); }\n"
             "vec4 saturate(vec4 x) { return clamp(x, 0.0, 1.0); }\n"
             "vec4 d3dLog(vec4 x) { float l = x.x == 0.0 ? -FLT_MAX : log2(abs(x.x)); return vec4(l); }\n"
             "vec4 d3dRcp(vec4 x) { float r = x.x == 0.0 ? FLT_MAX : 1.0 / x.x; return vec4(r); }\n"
             "vec4 d3dRsq(vec4 x) { float a = abs(x.x); float r = a == 0.0 ? FLT_MAX : inversesqrt(a); return vec4(r); }\n"
             "vec4 d3dPow(vec4 a, vec4 b) { float x = abs(a.x); float r = x == 0.0 ? (b.x == 0.0 ? 1.0 : 0.0) : exp2(b.x * log2(x)); return vec4(r); }\n"
             "vec4 d3dNrm(vec4 n) { float l = dot(n.xyz, n.xyz); return l > 0.0 ? n * inversesqrt(l) : n; }\n"
             "vec4 d3dSinCos(vec4 a) { return vec4(cos(a.x), sin(a.x), 0.0, 0.0); }\n"
             "vec4 d3dLit(vec4 s)\n{\n"
             "    vec4 d = vec4(1.0, 0.0, 0.0, 1.0);\n"
             "    if (s.x > 0.0) { d.y = s.x; d.z = s.y > 0.0 ? exp2(clamp(s.w, -128.0, 128.0) * log2(s.y)) : 0.0; }\n"
             "    return d;\n}\n";
        if (pixel)
            s += "bool AlphaPass(int f, float a, float r)\n{\n"
                 "    switch (f) { case 1: return false; case 2: return a < r; case 3: return a == r; case 4: return a <= r;\n"
                 "                 case 5: return a > r; case 6: return a != r; case 7: return a >= r; default: return true; }\n}\n"
                 "vec3 d3dSrgb(vec3 c) { c = saturate(c); return mix(1.055 * pow(c, vec3(1.0 / 2.4)) - 0.055, c * 12.92, lessThanEqual(c, vec3(0.0031308))); }\n";
        return s;
    }

    // uniform blocks and samplers (set 0, push descriptors; bindings in vk_shader.h)
    std::string Uniforms(bool pixel) const
    {
        std::string s;
        if (m_info.maxConstF >= 0)
            s += Fmt("layout(std140, set = 0, binding = %d) uniform %s { vec4 cf[%d]; };\n",
                     pixel ? kBindPsConstF : kBindVsConstF, pixel ? "PSConstF" : "VSConstF", pixel ? 224 : 256);
        if (m_info.usesIntOrBool)
            s += Fmt("layout(std140, set = 0, binding = %d) uniform %s { ivec4 i[16]; ivec4 b[16]; } ib;\n",
                     pixel ? kBindPsConstIB : kBindVsConstIB, pixel ? "PSConstIB" : "VSConstIB");
        s += Fmt("layout(std140, set = 0, binding = %d) uniform Driver { vec2 halfPixel; float alphaRef; int alphaFunc; } du;\n",
                 kBindDriver);
        for (int k = 0; k < 16; ++k)
        {
            if (!(m_info.samplersUsed & (1u << k)))
                continue;
            if (!pixel && k >= 4)
                continue;
            const int t = m_info.samplerType[k];
            const bool depth = pixel && (m_depthSamplers & (1u << k)) && t == 2;
            const bool compare = depth && (m_compareSamplers & (1u << k));
            const char *tt = compare ? "sampler2DShadow" : t == 3 ? "samplerCube" : t == 4 ? "sampler3D" : "sampler2D";
            s += Fmt("layout(set = 1, binding = %d) uniform %s tex%d;\n", (pixel ? kBindPsSampler0 : kBindVsSampler0) + k, tt, k);
        }
        return s;
    }

    std::string RelConstFn() const
    {
        if (m_defF.empty())
            return {};
        std::string s = "vec4 d3dConstF(int i)\n{\n    switch (i)\n    {\n";
        for (auto &kv : m_defF)
            s += Fmt("    case %d: return vec4(%s, %s, %s, %s);\n", kv.first, FloatLit(kv.second.imm[0]).c_str(),
                     FloatLit(kv.second.imm[1]).c_str(), FloatLit(kv.second.imm[2]).c_str(),
                     FloatLit(kv.second.imm[3]).c_str());
        s += m_info.maxConstF >= 0 ? "    default: return cf[i];\n    }\n}\n" : "    default: return vec4(0.0);\n    }\n}\n";
        return s;
    }

    // pixel shaders: which temporaries can be half precision (mediump; Adreno runs half floats at twice the rate and
    // in half the registers). Kept at full precision: every temporary that feeds a texture coordinate (a coordinate,
    // a shadow / depth comparison, gradients) or the depth output, and every one that holds a depth texture's value
    // or anything computed from it. The colour math is the rest. BO1_VK_HALF=0: all full precision.
    void ChooseRelaxedTemps()
    {
        m_relaxedTemps = 0;
        static const bool off = [] {
            const char *e = getenv("BO1_VK_HALF");
            return e && *e == '0';
        }();
        if (off || !m_p.pixel || m_p.major < 2 || m_maxTemp < 0 || m_maxTemp >= 64)
            return;
        uint64_t keep = 0, depthVal = 0; // temporaries kept full precision (coordinates), holding depth values
        auto bit = [](const Param &p) -> uint64_t {
            return p.type() == REG_TEMP && p.num() < 64 ? 1ull << p.num() : 0ull;
        };
        for (const Instr &in : m_p.instrs)
        {
            if (in.op == OP_TEX || in.op == OP_TEXLDL || in.op == OP_TEXLDD)
            {
                keep |= bit(in.src[0]);
                if (in.op == OP_TEXLDD)
                    keep |= bit(in.src[2]) | bit(in.src[3]);
                const int k = in.src[1].num();
                if (k < 16 && (m_depthSamplers & (1u << k)) && in.hasDst)
                    depthVal |= bit(in.dst);
            }
            if (in.hasDst && in.dst.type() == REG_DEPTHOUT)
                for (int k = 0; k < in.nsrc; ++k)
                    keep |= bit(in.src[k]);
        }
        // flow-insensitive: a kept destination keeps its sources; a depth value's results are depth values
        for (bool changed = true; changed;)
        {
            changed = false;
            for (const Instr &in : m_p.instrs)
            {
                if (!in.hasDst || in.dst.type() != REG_TEMP || in.op == OP_DCL || in.op == OP_DEF)
                    continue;
                const uint64_t d = bit(in.dst);
                uint64_t srcs = 0;
                for (int k = 0; k < in.nsrc && k < 4; ++k)
                    srcs |= bit(in.src[k]);
                if (in.op == OP_TEX || in.op == OP_TEXLDL || in.op == OP_TEXLDD)
                    srcs = 0; // a sample's result doesn't carry its coordinate's precision
                if ((keep & d) && (srcs & ~keep))
                {
                    keep |= srcs;
                    changed = true;
                }
                if ((depthVal & srcs) && !(depthVal & d))
                {
                    depthVal |= d;
                    changed = true;
                }
            }
        }
        const uint64_t all = m_maxTemp >= 63 ? ~0ull : (1ull << (m_maxTemp + 1)) - 1;
        m_relaxedTemps = all & ~keep & ~depthVal;
    }

    std::string Locals() const
    {
        std::string s;
        // vertex shaders: no contraction or reassociation, so two shaders computing a position the same way get
        // bit-identical results (a depth prepass and the lit pass compare depth for LESSEQUAL / EQUAL)
        const char *q = m_p.pixel ? "" : "precise ";
        for (int k = 0; k <= m_maxTemp; ++k)
            s += Fmt("    %s%svec4 r%d = vec4(0.0);\n", q, k < 64 && (m_relaxedTemps >> k & 1) ? "mediump " : "", k);
        if (m_usesA0)
            s += "    ivec4 a0 = ivec4(0);\n";
        if (m_usesAL)
            s += "    int aL = 0;\n";
        if (m_usesP0)
            s += "    bvec4 p0 = bvec4(false);\n";
        for (auto &kv : m_defF)
            s += Fmt("    const vec4 cd%d = vec4(%s, %s, %s, %s);\n", kv.first, FloatLit(kv.second.imm[0]).c_str(),
                     FloatLit(kv.second.imm[1]).c_str(), FloatLit(kv.second.imm[2]).c_str(),
                     FloatLit(kv.second.imm[3]).c_str());
        for (auto &kv : m_defI)
            s += Fmt("    const ivec4 id%d = ivec4(%d, %d, %d, %d);\n", kv.first, (int)kv.second.imm[0], (int)kv.second.imm[1],
                     (int)kv.second.imm[2], (int)kv.second.imm[3]);
        for (auto &kv : m_defB)
            s += Fmt("    const bool bd%d = %s;\n", kv.first, kv.second.imm[0] ? "true" : "false");
        return s;
    }

    // the vertex input's GLSL type for its Vulkan format (the integer ones must be read as integers)
    static const char *AttrType(int declType)
    {
        switch (declType)
        {
        case 5: return "uvec4"; // UBYTE4: R8G8B8A8_UINT
        case 6: return "ivec2"; // SHORT2: R16G16_SINT
        case 7: return "ivec4"; // SHORT4: R16G16B16A16_SINT
        case 13: return "uint"; // UDEC3: R32_UINT
        default: return "vec4";
        }
    }
    static std::string AttrConvert(int declType, const std::string &e)
    {
        switch (declType)
        {
        case 5: return "vec4(" + e + ")";
        case 6: return "vec4(vec2(" + e + "), 0.0, 1.0)";
        case 7: return "vec4(" + e + ")";
        case 13: return "vec4(float(" + e + " & 1023u), float((" + e + " >> 10) & 1023u), float((" + e + " >> 20) & 1023u), 1.0)";
        case 14: return "vec4((" + e + ").xyz, 1.0)";
        default: return e;
        }
    }

    // --- operands
    std::string RelIndex(const Param &p) const
    {
        if (!p.relative())
            return "";
        if (!p.hasRel)
            return " + a0.x"; // vs_2_0 without the extra token
        Param r;
        r.tok = p.rel;
        if (r.type() == REG_LOOP)
            return " + aL";
        const int comp = (int)((p.rel >> 16) & 3);
        return Fmt(" + a0.%c", kComp[comp]);
    }

    // the register as a float4 lvalue / rvalue, without swizzle
    std::string RegName(const Param &p, int offset = 0, bool asDst = false) const
    {
        const int n = p.num() + offset;
        switch (p.type())
        {
        case REG_TEMP:
        case REG_TEMPFLOAT16: return Fmt("r%d", n);
        case REG_INPUT: return Fmt("v%d", n);
        case REG_CONST:
        case REG_CONST2:
        case REG_CONST3:
        case REG_CONST4:
        {
            const int idx = ConstIndex(p) + offset;
            if (!p.relative() && m_defF.count(idx))
                return Fmt("cd%d", idx);
            if (p.relative())
            {
                const int cap = m_p.pixel ? 223 : 255;
                if (!m_defF.empty())
                    return Fmt("d3dConstF(clamp(%d%s, 0, %d))", idx, RelIndex(p).c_str(), cap);
                return Fmt("cf[clamp(%d%s, 0, %d)]", idx, RelIndex(p).c_str(), cap);
            }
            return Fmt("cf[%d]", idx);
        }
        case REG_ADDR: return m_p.pixel ? Fmt("t%d", n) : std::string(asDst ? "a0" : "float4(a0)");
        case REG_RASTOUT: return n == 0 ? "oPos" : n == 1 ? "oFog" : "oPts";
        case REG_ATTROUT: return Fmt("oD%d", n);
        case REG_OUTPUT: return m_p.major >= 3 ? Fmt("o%d", n) : Fmt("oT%d", n);
        case REG_CONSTINT: return m_defI.count(n) ? Fmt("float4(id%d)", n) : Fmt("float4(ib.i[%d])", n);
        case REG_CONSTBOOL: return m_defB.count(n) ? Fmt("float4(bd%d)", n) : Fmt("float4(ib.b[%d].x != 0)", n);
        case REG_COLOROUT: return Fmt("oC%d", n);
        case REG_DEPTHOUT: return "oDepth";
        case REG_LOOP: return "float4(aL)";
        case REG_MISCTYPE: return n == 0 ? "vPos" : "vFace";
        case REG_PREDICATE: return asDst ? "p0" : "float4(p0)";
        default: return "float4(0.0)";
        }
    }

    std::string Swz(uint32_t swz) const
    {
        if (swz == 0xE4)
            return "";
        std::string s = ".";
        for (int k = 0; k < 4; ++k)
            s += kComp[(swz >> (k * 2)) & 3];
        return s;
    }

    std::string Src(const Param &p, int offset = 0) const
    {
        std::string e = RegName(p, offset) + Swz(p.swizzle());
        switch (p.srcMod())
        {
        case 0: return e;
        case 1: return "(-" + e + ")";
        case 2: return "(" + e + " - 0.5)";
        case 3: return "(-(" + e + " - 0.5))";
        case 4: return "(2.0 * " + e + " - 1.0)";
        case 5: return "(-(2.0 * " + e + " - 1.0))";
        case 6: return "(1.0 - " + e + ")";
        case 7: return "(2.0 * " + e + ")";
        case 8: return "(-2.0 * " + e + ")";
        case 9: return "(" + e + " / " + RegName(p, offset) + ".zzzz)";
        case 10: return "(" + e + " / " + RegName(p, offset) + ".wwww)";
        case 11: return "abs(" + e + ")";
        case 12: return "(-abs(" + e + "))";
        case 13: return "vec4(not(bvec4(" + e + ")))";
        default: return e;
        }
    }

    // a boolean condition from a bool / predicate source
    std::string BoolSrc(const Param &p) const
    {
        if (p.type() == REG_CONSTBOOL)
        {
            std::string b = m_defB.count(p.num()) ? Fmt("bd%d", p.num()) : Fmt("(ib.b[%d].x != 0)", p.num());
            return p.srcMod() == 13 ? "!" + b : b;
        }
        if (p.type() == REG_PREDICATE)
        {
            std::string b = Fmt("p0.%c", kComp[p.swizzle() & 3]);
            return p.srcMod() == 13 ? "!" + b : b;
        }
        return "(" + Src(p) + ".x != 0.0)";
    }

    static const char *CmpFn(int c) // the componentwise comparison
    {
        switch (c & 7)
        {
        case 1: return "greaterThan";
        case 2: return "equal";
        case 3: return "greaterThanEqual";
        case 4: return "lessThan";
        case 5: return "notEqual";
        case 6: return "lessThanEqual";
        default: return "notEqual";
        }
    }

    static const char *CmpOp(int c)
    {
        switch (c & 7)
        {
        case 1: return ">";
        case 2: return "==";
        case 3: return ">=";
        case 4: return "<";
        case 5: return "!=";
        case 6: return "<=";
        default: return "!=";
        }
    }

    std::string Assign(const Instr &in, const std::string &value)
    {
        const Param &d = in.dst;
        uint32_t mask = d.mask();
        if (!mask)
            mask = 0xF;
        const std::string m = MaskStr(mask);
        std::string v = value;
        if (d.resultMod() & 1)
            v = "saturate(" + v + ")";
        const std::string reg = RegName(d, 0, true);
        if (d.type() == REG_ADDR && !m_p.pixel)
            v = "int4(floor(" + v + " + 0.5))";
        if (in.predicated)
        {
            const std::string pr = Fmt("p0%s", Swz(in.pred.swizzle()).c_str());
            const bool neg = in.pred.srcMod() == 13;
            const std::string tmp = d.type() == REG_ADDR && !m_p.pixel ? "ivec4" : "vec4";
            std::string cond = Fmt("bvec4(%s).%s", pr.c_str(), m.c_str());
            if (m.size() == 1)
                cond = (neg ? "!" : "") + cond;
            else if (neg)
                cond = "not(" + cond + ")";
            return Fmt("    { %s t_ = %s; %s.%s = mix(%s.%s, t_.%s, %s); }\n", tmp.c_str(), v.c_str(), reg.c_str(), m.c_str(),
                       reg.c_str(), m.c_str(), m.c_str(), cond.c_str());
        }
        if (d.type() == REG_PREDICATE)
            return Fmt("    p0.%s = notEqual(vec4(%s), vec4(0.0)).%s;\n", m.c_str(), v.c_str(), m.c_str());
        return Fmt("    %s.%s = (%s).%s;\n", reg.c_str(), m.c_str(), v.c_str(), m.c_str());
    }

    std::string Sample(const Instr &in, const std::string &coord, const Param &sampler, const char *mode,
                       const std::string &ddx = "", const std::string &ddy = "")
    {
        const int k = sampler.num();
        const int t = k < 16 ? m_info.samplerType[k] : 2;
        const std::string c = coord;
        const bool project = in.op == OP_TEX && (in.ctrl & 1);
        const bool depth = (m_depthSamplers & (1u << k)) && t == 2 && m_p.pixel;
        const bool compare = depth && (m_compareSamplers & (1u << k));
        if (!m_p.pixel && k >= 4)
            return "vec4(0.0)"; // vs has 4 vertex texture samplers
        std::string uv;
        if (t == 3 || t == 4)
            uv = project ? "(" + c + ".xyz / " + c + ".w)" : c + ".xyz";
        else
            uv = project ? "(" + c + ".xy / " + c + ".w)" : c + ".xy";
        const std::string ref = project ? "(" + c + ".z / " + c + ".w)" : c + ".z";
        const std::string tex = Fmt("tex%d", k);
        std::string e;
        if (compare)
        {
            // shadow map: hardware comparison (the D3D9 depth-texture fetch-4 / PCF path), the reference clamped
            const std::string arg = "vec3(" + uv + ", saturate(" + ref + "))";
            e = !strcmp(mode, "level") || !m_p.pixel ? "vec4(textureLod(" + tex + ", " + arg + ", 0.0))"
                                                    : "vec4(texture(" + tex + ", " + arg + "))";
        }
        else
        {
            if (!strcmp(mode, "bias"))
                e = "texture(" + tex + ", " + uv + ", " + c + ".w)";
            else if (!strcmp(mode, "level"))
                e = "textureLod(" + tex + ", " + uv + ", " + c + ".w)";
            else if (!strcmp(mode, "grad"))
            {
                const char *sw = t == 3 || t == 4 ? ".xyz" : ".xy";
                e = "textureGrad(" + tex + ", " + uv + ", " + ddx + sw + ", " + ddy + sw + ")";
            }
            else if (!m_p.pixel)
                e = "textureLod(" + tex + ", " + uv + ", 0.0)";
            else
                e = "texture(" + tex + ", " + uv + ")";
            if (depth)
                e = "vec4(" + e + ".x)";
        }
        return e + Swz(sampler.swizzle());
    }

    bool Instruction(const Instr &in, std::string &s, int depth)
    {
        const Param *S = in.src;
        auto A = [&](int k) { return Src(S[k]); };
        switch (in.op)
        {
        case OP_NOP:
        case OP_DCL:
        case OP_DEF:
        case OP_DEFI:
        case OP_DEFB:
        case OP_PHASE:
            return true;
        case OP_MOV:
        case OP_MOVA: s += Assign(in, A(0)); return true;
        case OP_ADD: s += Assign(in, A(0) + " + " + A(1)); return true;
        case OP_SUB: s += Assign(in, A(0) + " - " + A(1)); return true;
        case OP_MUL: s += Assign(in, A(0) + " * " + A(1)); return true;
        case OP_MAD: s += Assign(in, "fma(" + A(0) + ", " + A(1) + ", " + A(2) + ")"); return true;
        case OP_RCP: s += Assign(in, "d3dRcp(" + A(0) + ")"); return true;
        case OP_RSQ: s += Assign(in, "d3dRsq(" + A(0) + ")"); return true;
        case OP_DP3: s += Assign(in, "float4(dot((" + A(0) + ").xyz, (" + A(1) + ").xyz))"); return true;
        case OP_DP4: s += Assign(in, "float4(dot(" + A(0) + ", " + A(1) + "))"); return true;
        case OP_MIN: s += Assign(in, "min(" + A(0) + ", " + A(1) + ")"); return true;
        case OP_MAX: s += Assign(in, "max(" + A(0) + ", " + A(1) + ")"); return true;
        case OP_SLT: s += Assign(in, "vec4(lessThan(" + A(0) + ", " + A(1) + "))"); return true;
        case OP_SGE: s += Assign(in, "vec4(greaterThanEqual(" + A(0) + ", " + A(1) + "))"); return true;
        case OP_EXP:
        case OP_EXPP: s += Assign(in, "float4(exp2((" + A(0) + ").x))"); return true;
        case OP_LOG:
        case OP_LOGP: s += Assign(in, "d3dLog(" + A(0) + ")"); return true;
        case OP_LIT: s += Assign(in, "d3dLit(" + A(0) + ")"); return true;
        case OP_DST:
            s += Assign(in, "float4(1.0, (" + A(0) + ").y * (" + A(1) + ").y, (" + A(0) + ").z, (" + A(1) + ").w)");
            return true;
        case OP_LRP: s += Assign(in, "mix(" + A(2) + ", " + A(1) + ", " + A(0) + ")"); return true;
        case OP_FRC: s += Assign(in, "fract(" + A(0) + ")"); return true;
        case OP_POW: s += Assign(in, "d3dPow(" + A(0) + ", " + A(1) + ")"); return true;
        case OP_CRS: s += Assign(in, "float4(cross((" + A(0) + ").xyz, (" + A(1) + ").xyz), 0.0)"); return true;
        case OP_SGN: s += Assign(in, "sign(" + A(0) + ")"); return true;
        case OP_ABS: s += Assign(in, "abs(" + A(0) + ")"); return true;
        case OP_NRM:
            s += Assign(in, "d3dNrm(" + A(0) + ")");
            return true;
        case OP_SINCOS:
            s += Assign(in, "d3dSinCos(" + A(0) + ")");
            return true;
        case OP_CMP: s += Assign(in, "mix(" + A(2) + ", " + A(1) + ", greaterThanEqual(" + A(0) + ", vec4(0.0)))"); return true;
        case OP_CND: s += Assign(in, "mix(" + A(2) + ", " + A(1) + ", greaterThan(" + A(0) + ", vec4(0.5)))"); return true;
        case OP_DP2ADD:
            s += Assign(in, "float4(dot((" + A(0) + ").xy, (" + A(1) + ").xy) + (" + A(2) + ").x)");
            return true;
        case OP_DSX: s += Assign(in, "dFdx(" + A(0) + ")"); return true;
        case OP_DSY: s += Assign(in, "dFdy(" + A(0) + ")"); return true;
        case OP_M4x4:
        case OP_M4x3:
        case OP_M3x4:
        case OP_M3x3:
        case OP_M3x2:
        {
            const int rows = in.op == OP_M4x4 || in.op == OP_M3x4 ? 4 : in.op == OP_M3x2 ? 2 : 3;
            const bool four = in.op == OP_M4x4 || in.op == OP_M4x3;
            std::string v = "float4(";
            for (int r = 0; r < 4; ++r)
            {
                if (r)
                    v += ", ";
                if (r < rows)
                    v += four ? "dot(" + A(0) + ", " + Src(S[1], r) + ")"
                              : "dot((" + A(0) + ").xyz, (" + Src(S[1], r) + ").xyz)";
                else
                    v += "0.0";
            }
            v += ")";
            s += Assign(in, v);
            return true;
        }
        case OP_TEX: // texld (ps_2_0+): dst, coord, sampler
            s += Assign(in, Sample(in, A(0), S[1], (in.ctrl & 2) ? "bias" : "plain"));
            return true;
        case OP_TEXLDL: s += Assign(in, Sample(in, A(0), S[1], "level")); return true;
        case OP_TEXLDD: s += Assign(in, Sample(in, A(0), S[1], "grad", A(2), A(3))); return true;
        case OP_TEXKILL:
        {
            // D3D9 SM2/SM3 texkill always tests the first three components (x, y, z < 0)
            Param p = in.hasDst ? in.dst : S[0];
            const uint32_t mask = (p.mask() & 0x7) ? (p.mask() & 0x7) : 0x7;
            const std::string m = MaskStr(mask);
            if (m.size() == 1)
                s += Fmt("    if (%s.%s < 0.0) discard;\n", RegName(p).c_str(), m.c_str());
            else
                s += Fmt("    if (any(lessThan(%s.%s, vec%d(0.0)))) discard;\n", RegName(p).c_str(), m.c_str(), (int)m.size());
            return true;
        }
        case OP_SETP:
        {
            const std::string m = MaskStr(in.dst.mask() ? in.dst.mask() : 0xF);
            s += Fmt("    { bvec4 t_ = %s(%s, %s); p0.%s = t_.%s; }\n", CmpFn(in.ctrl), A(0).c_str(), A(1).c_str(), m.c_str(),
                     m.c_str());
            return true;
        }
        case OP_IF: s += "    if (" + BoolSrc(S[0]) + ") {\n"; return true;
        case OP_IFC: s += Fmt("    if ((%s).x %s (%s).x) {\n", A(0).c_str(), CmpOp(in.ctrl), A(1).c_str()); return true;
        case OP_ELSE: s += "    } else {\n"; return true;
        case OP_ENDIF: s += "    }\n"; return true;
        case OP_REP:
        {
            const int id = m_loopId++;
            const std::string cnt = S[0].type() == REG_CONSTINT
                                        ? (m_defI.count(S[0].num()) ? Fmt("id%d.x", S[0].num()) : Fmt("ib.i[%d].x", S[0].num()))
                                        : "int((" + A(0) + ").x)";
            s += Fmt("    for (int rep%d = 0, repN%d = min(%s, 255); rep%d < repN%d; ++rep%d) {\n", id, id, cnt.c_str(), id, id, id);
            return true;
        }
        case OP_ENDREP: s += "    }\n"; return true;
        case OP_LOOP:
        {
            // loop aL, i#: count i.x, start i.y, step i.z
            const int id = m_loopId++;
            const Param &ip = S[1];
            const std::string iv = m_defI.count(ip.num()) ? Fmt("id%d", ip.num()) : Fmt("ib.i[%d]", ip.num());
            s += Fmt("    { int aLsave%d = aL; int4 li%d = %s; aL = li%d.y;\n", id, id, iv.c_str(), id);
            s += Fmt("    for (int lk%d = 0; lk%d < min(li%d.x, 255); ++lk%d, aL += li%d.z) {\n", id, id, id, id, id);
            m_loopStack.push_back(id);
            return true;
        }
        case OP_ENDLOOP:
        {
            const int id = m_loopStack.empty() ? 0 : m_loopStack.back();
            if (!m_loopStack.empty())
                m_loopStack.pop_back();
            s += Fmt("    } aL = aLsave%d; }\n", id);
            return true;
        }
        case OP_BREAK: s += "    break;\n"; return true;
        case OP_BREAKC: s += Fmt("    if ((%s).x %s (%s).x) break;\n", A(0).c_str(), CmpOp(in.ctrl), A(1).c_str()); return true;
        case OP_BREAKP: s += "    if (" + BoolSrc(S[0]) + ") break;\n"; return true;
        case OP_CALL:
        case OP_CALLNZ:
        {
            const int label = S[0].num();
            auto it = m_labels.find(label);
            if (it == m_labels.end() || depth > 8)
            {
                m_p.error = Fmt("call to missing label %d", label);
                return false;
            }
            if (in.op == OP_CALLNZ)
                s += "    if (" + BoolSrc(S[1]) + ") {\n";
            else
                s += "    {\n";
            for (size_t k = it->second.first; k < it->second.second; ++k)
                if (!Instruction(m_p.instrs[k], s, depth + 1))
                    return false;
            s += "    }\n";
            return true;
        }
        case OP_RET:
        case OP_LABEL: return true;
        default:
            m_p.error = Fmt("unsupported instruction %d", in.op);
            return false;
        }
    }

    bool Body(std::string &s)
    {
        // main runs to the first label; each "label N ... ret" after it is a subroutine (inlined at its calls)
        size_t mainEnd = m_p.instrs.size();
        for (size_t k = 0; k < m_p.instrs.size(); ++k)
            if (m_p.instrs[k].op == OP_LABEL)
            {
                if (mainEnd == m_p.instrs.size())
                    mainEnd = k;
                size_t e = k + 1;
                while (e < m_p.instrs.size() && m_p.instrs[e].op != OP_LABEL)
                    ++e;
                size_t bodyEnd = e;
                if (bodyEnd > k + 1 && m_p.instrs[bodyEnd - 1].op == OP_RET)
                    --bodyEnd;
                m_labels[m_p.instrs[k].src[0].num()] = { k + 1, bodyEnd };
            }
        for (size_t k = 0; k < mainEnd; ++k)
        {
            if (m_p.instrs[k].op == OP_RET)
                break;
            if (!Instruction(m_p.instrs[k], s, 0))
                return false;
        }
        return true;
    }

    Program &m_p;
    ShaderInfo &m_info;
        std::vector<Dcl> m_dclOut, m_dclIn, m_dclTex;
    std::map<int, Instr> m_defF, m_defI, m_defB;
    std::map<int, std::pair<size_t, size_t>> m_labels;
    std::vector<int> m_loopStack;
    int m_maxTemp = -1, m_maxInput = -1, m_maxOut = -1, m_loopId = 0;
    uint64_t m_relaxedTemps = 0; // pixel shaders: temporaries declared mediump (RelaxedPrecision: half floats)
    bool m_usesA0 = false, m_usesAL = false, m_usesP0 = false, m_usesVPos = false, m_usesVFace = false,
         m_usesRelConst = false;
    uint32_t m_depthSamplers = 0, m_compareSamplers = 0;
};
} // namespace

int VaryingLocation(Semantic s)
{
    switch (s.usage)
    {
    case U_TEXCOORD: return s.index < 16 ? s.index : 31;
    case U_COLOR: return 16 + (s.index & 1);
    case U_FOG: return 18;
    case U_POSITION: return 19;
    case 3: return 20; // NORMAL
    case 6: return 21; // TANGENT
    case 7: return 22; // BINORMAL
    case 1: return 23; // BLENDWEIGHT
    case 2: return 24; // BLENDINDICES
    case 12: return 25; // DEPTH
    default: return 26 + (s.index % 5);
    }
}

ShaderInfo AnalyzeShader(const uint32_t *code, size_t words)
{
    ShaderInfo info;
    Program prog;
    if (!Parse(code, words, prog))
    {
        info.error = prog.error;
        return info;
    }
    Translator t(prog, info);
    t.Analyze();
    info.ok = true;
    return info;
}

bool TranslateVertexShader(const uint32_t *code, size_t words, const VertexVariant &v, std::string &glsl, ShaderInfo &info)
{
    info = ShaderInfo();
    Program prog;
    if (!Parse(code, words, prog) || prog.pixel)
    {
        info.error = prog.pixel ? "not a vertex shader" : prog.error;
        return false;
    }
    Translator t(prog, info);
    t.Analyze();
    if (!t.EmitVertex(v, glsl))
    {
        info.error = prog.error;
        return false;
    }
    info.ok = true;
    return true;
}

bool TranslatePixelShader(const uint32_t *code, size_t words, const PixelVariant &v, std::string &glsl, ShaderInfo &info)
{
    info = ShaderInfo();
    Program prog;
    if (!Parse(code, words, prog) || !prog.pixel)
    {
        info.error = !prog.pixel ? "not a pixel shader" : prog.error;
        return false;
    }
    Translator t(prog, info);
    t.Analyze();
    if (!t.EmitPixel(v, glsl))
    {
        info.error = prog.error;
        return false;
    }
    info.ok = true;
    return true;
}
} // namespace bo1vk
