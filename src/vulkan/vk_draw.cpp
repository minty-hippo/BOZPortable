#include "vk_sgsr2.h"
// BOZportable native Vulkan renderer: draws. The Direct3D 9 state at each draw becomes a pipeline (shaders, vertex
// layout, blend, target formats: everything else is dynamic state), push descriptors (constants, textures) and the
// draw call. Shaders and pipelines the draw needs are built on worker threads; until they are ready the draw is
// skipped, so the game never waits for a compile (r_asyncShaders).
#include "vk_device.h"
#include "vk_ffshaders.h"

#include <shaderc/shaderc.hpp>

#include <algorithm>
#include <cmath>
#include <chrono>
#include <thread>
#include <cstring>
#include <filesystem>
#include <map>

namespace bo1vk
{
// debug: one frame's device calls in order, runs of identical lines collapsed (main\\vk_validate containing glsl)
void DbgSeq(const char *line)
{
    static std::string last;
    static int runs = 0, same = 0;
    if (last == line)
    {
        ++same;
        return;
    }
    if (!last.empty() && runs < 1500)
        Log("seq x%d: %s", same, last.c_str());
    ++runs;
    last = line;
    same = 1;
}

// ---------------------------------------------------------------------------------------------------------------------
// GLSL -> SPIR-V (shaderc), kept on disk by the source's hash
static bool LoadFile(const std::string &path, std::vector<uint32_t> &out)
{
    FILE *f = fopen(path.c_str(), "rb");
    if (!f)
        return false;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    bool ok = n > 0 && n % 4 == 0;
    if (ok)
    {
        out.resize((size_t)n / 4);
        ok = fread(out.data(), 1, (size_t)n, f) == (size_t)n && out[0] == 0x07230203u;
    }
    fclose(f);
    return ok;
}

static VkShaderModule CompileModule(const std::string &glsl, bool pixel, const char *name, std::string *err)
{
    static std::once_flag dirOnce;
    const std::string dir = g_vk.cacheDir + "/spirv";
    std::call_once(dirOnce, [&] {
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
    });
    char file[64];
    snprintf(file, sizeof(file), "/%016llx.spv", (unsigned long long)HashBytes(glsl.data(), glsl.size()));
    std::vector<uint32_t> spv;
    if (!LoadFile(dir + file, spv))
    {
        thread_local shaderc::Compiler compiler;
        shaderc::CompileOptions opt;
        opt.SetTargetEnvironment(shaderc_target_env_vulkan, shaderc_env_version_vulkan_1_3);
        opt.SetOptimizationLevel(shaderc_optimization_level_zero); // the driver optimises; this keeps compiles short
        auto r = compiler.CompileGlslToSpv(glsl, pixel ? shaderc_fragment_shader : shaderc_vertex_shader, name, opt);
        if (r.GetCompilationStatus() != shaderc_compilation_status_success)
        {
            if (err)
                *err = r.GetErrorMessage();
            return VK_NULL_HANDLE;
        }
        spv.assign(r.cbegin(), r.cend());
        const std::string tmp = dir + file + ".tmp";
        if (FILE *f = fopen(tmp.c_str(), "wb"))
        {
            fwrite(spv.data(), 4, spv.size(), f);
            fclose(f);
            BO1Vk_ReplaceFile(tmp, dir + file);
        }
    }
    VkShaderModuleCreateInfo ci = { VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
    ci.codeSize = spv.size() * 4;
    ci.pCode = spv.data();
    VkShaderModule m = VK_NULL_HANDLE;
    vkCreateShaderModule(g_vk.dev, &ci, nullptr, &m);
    return m;
}

// a failed translation / compile, once per shader, with the GLSL (main\vkcache\failed\*.glsl)
static void LogFailure(uint64_t hash, bool pixel, const std::string &glsl, const std::string &err)
{
    static std::mutex mx;
    static std::unordered_map<uint64_t, bool> seen;
    std::lock_guard<std::mutex> lock(mx);
    if (seen[hash])
        return;
    seen[hash] = true;
    Log("%s shader %016llx failed: %.300s", pixel ? "pixel" : "vertex", (unsigned long long)hash, err.c_str());
    const std::string dir = g_vk.cacheDir + "/failed";
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    char name[64];
    snprintf(name, sizeof(name), "/%016llx.%s.glsl", (unsigned long long)hash, pixel ? "ps" : "vs");
    if (FILE *f = fopen((dir + name).c_str(), "wb"))
    {
        fprintf(f, "// %s\n", err.c_str());
        fwrite(glsl.data(), 1, glsl.size(), f);
        fclose(f);
    }
}

// builds a variant (call with its mutex held, or from the one thread that has it)
static void BuildModule(ShaderModule &m, const std::vector<uint32_t> &code, uint64_t hash, bool pixel,
                        const VertexVariant *vv, const PixelVariant *pv, bool points)
{
    if (m.state.load() != 0)
        return;
    std::string glsl;
    ShaderInfo info;
    const bool ok = pixel ? TranslatePixelShader(code.data(), code.size(), *pv, glsl, info)
                          : TranslateVertexShader(code.data(), code.size(), *vv, glsl, info);
    if (!ok)
    {
        LogFailure(hash, pixel, glsl, "translation: " + info.error);
        m.state = -1;
        return;
    }
    if (points && !info.writesPointSize)
    {
        // Vulkan needs a point size for point lists: Direct3D 9's default (1)
        const size_t at = glsl.rfind("    gl_Position = pos_;");
        if (at != std::string::npos)
            glsl.insert(at, "    gl_PointSize = 1.0;\n");
    }
    if (g_vk.dumpGlsl)
    {
        // main\vkcache\glsl\<shader>.<variant>.vs/ps.glsl (main\vk_validate containing "glsl")
        static std::once_flag once;
        const std::string dir = g_vk.cacheDir + "/glsl";
        std::call_once(once, [&] {
            std::error_code ec;
            std::filesystem::create_directories(dir, ec);
        });
        char fn[80];
        snprintf(fn, sizeof(fn), "/%016llx.%08x.%s.glsl", (unsigned long long)hash,
                 (unsigned)HashBytes(glsl.data(), glsl.size()), pixel ? "ps" : "vs");
        if (FILE *f = fopen((dir + fn).c_str(), "wb"))
        {
            fwrite(glsl.data(), 1, glsl.size(), f);
            fclose(f);
        }
    }
    std::string err;
    char name[40];
    snprintf(name, sizeof(name), "%016llx.%s", (unsigned long long)hash, pixel ? "ps" : "vs");
    m.module = CompileModule(glsl, pixel, name, &err);
    if (!m.module)
    {
        LogFailure(hash, pixel, glsl, err);
        m.state = -1;
        return;
    }
    m.info = info;
    m.state = 1;
}

// ---------------------------------------------------------------------------------------------------------------------
// workers
void Device::Enqueue(std::function<void()> job)
{
    ++m_jobsTotal;
    {
        std::lock_guard<std::mutex> lock(m_jobMx);
        m_jobs.push_back(std::move(job));
    }
    m_jobCv.notify_one();
}

void Device::WorkerLoop()
{
    for (;;)
    {
        std::function<void()> job;
        {
            std::unique_lock<std::mutex> lock(m_jobMx);
            m_jobCv.wait(lock, [this] { return m_quit || !m_jobs.empty(); });
            if (m_quit)
                return;
            job = std::move(m_jobs.front());
            m_jobs.pop_front();
        }
        job();
        ++m_jobsDone;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// formats and state translation
static VkFormat DeclFormat(int t)
{
    switch (t)
    {
    case D3DDECLTYPE_FLOAT1: return VK_FORMAT_R32_SFLOAT;
    case D3DDECLTYPE_FLOAT2: return VK_FORMAT_R32G32_SFLOAT;
    case D3DDECLTYPE_FLOAT3: return VK_FORMAT_R32G32B32_SFLOAT;
    case D3DDECLTYPE_FLOAT4: return VK_FORMAT_R32G32B32A32_SFLOAT;
    case D3DDECLTYPE_D3DCOLOR: return VK_FORMAT_B8G8R8A8_UNORM;
    case D3DDECLTYPE_UBYTE4: return VK_FORMAT_R8G8B8A8_UINT;
    case D3DDECLTYPE_SHORT2: return VK_FORMAT_R16G16_SINT;
    case D3DDECLTYPE_SHORT4: return VK_FORMAT_R16G16B16A16_SINT;
    case D3DDECLTYPE_UBYTE4N: return VK_FORMAT_R8G8B8A8_UNORM;
    case D3DDECLTYPE_SHORT2N: return VK_FORMAT_R16G16_SNORM;
    case D3DDECLTYPE_SHORT4N: return VK_FORMAT_R16G16B16A16_SNORM;
    case D3DDECLTYPE_USHORT2N: return VK_FORMAT_R16G16_UNORM;
    case D3DDECLTYPE_USHORT4N: return VK_FORMAT_R16G16B16A16_UNORM;
    case D3DDECLTYPE_UDEC3: return VK_FORMAT_R32_UINT;
    case D3DDECLTYPE_DEC3N: return VK_FORMAT_A2B10G10R10_SNORM_PACK32;
    case D3DDECLTYPE_FLOAT16_2: return VK_FORMAT_R16G16_SFLOAT;
    case D3DDECLTYPE_FLOAT16_4: return VK_FORMAT_R16G16B16A16_SFLOAT;
    default: return VK_FORMAT_UNDEFINED;
    }
}

static VkBlendFactor BlendFactor(DWORD b, bool noDestAlpha)
{
    switch (b)
    {
    case D3DBLEND_ZERO: return VK_BLEND_FACTOR_ZERO;
    case D3DBLEND_ONE: return VK_BLEND_FACTOR_ONE;
    case D3DBLEND_SRCCOLOR: return VK_BLEND_FACTOR_SRC_COLOR;
    case D3DBLEND_INVSRCCOLOR: return VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case D3DBLEND_SRCALPHA: return VK_BLEND_FACTOR_SRC_ALPHA;
    case D3DBLEND_INVSRCALPHA: return VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case D3DBLEND_DESTALPHA: return noDestAlpha ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_DST_ALPHA;
    case D3DBLEND_INVDESTALPHA: return noDestAlpha ? VK_BLEND_FACTOR_ZERO : VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case D3DBLEND_DESTCOLOR: return VK_BLEND_FACTOR_DST_COLOR;
    case D3DBLEND_INVDESTCOLOR: return VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    case D3DBLEND_SRCALPHASAT: return VK_BLEND_FACTOR_SRC_ALPHA_SATURATE;
    case D3DBLEND_BLENDFACTOR: return VK_BLEND_FACTOR_CONSTANT_COLOR;
    case D3DBLEND_INVBLENDFACTOR: return VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR;
    default: return VK_BLEND_FACTOR_ONE;
    }
}

static VkBlendOp BlendOp(DWORD op)
{
    switch (op)
    {
    case D3DBLENDOP_SUBTRACT: return VK_BLEND_OP_SUBTRACT;
    case D3DBLENDOP_REVSUBTRACT: return VK_BLEND_OP_REVERSE_SUBTRACT;
    case D3DBLENDOP_MIN: return VK_BLEND_OP_MIN;
    case D3DBLENDOP_MAX: return VK_BLEND_OP_MAX;
    default: return VK_BLEND_OP_ADD;
    }
}

static VkCompareOp CompareOp(DWORD f)
{
    return f >= 1 && f <= 8 ? (VkCompareOp)(f - 1) : VK_COMPARE_OP_ALWAYS;
}

static VkStencilOp StencilOp(DWORD op)
{
    return op >= 1 && op <= 8 ? (VkStencilOp)(op - 1) : VK_STENCIL_OP_KEEP;
}

static VkSamplerAddressMode AddressMode(DWORD a)
{
    switch (a)
    {
    case D3DTADDRESS_MIRROR: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
    case D3DTADDRESS_CLAMP: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    case D3DTADDRESS_BORDER: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
    case D3DTADDRESS_MIRRORONCE: return VK_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE;
    default: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
    }
}

static UINT VertexCount(D3DPRIMITIVETYPE t, UINT prims)
{
    switch (t)
    {
    case D3DPT_POINTLIST: return prims;
    case D3DPT_LINELIST: return prims * 2;
    case D3DPT_LINESTRIP: return prims + 1;
    case D3DPT_TRIANGLELIST: return prims * 3;
    case D3DPT_TRIANGLESTRIP:
    case D3DPT_TRIANGLEFAN: return prims + 2;
    default: return 0;
    }
}

static VkPrimitiveTopology Topology(D3DPRIMITIVETYPE t)
{
    switch (t)
    {
    case D3DPT_POINTLIST: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case D3DPT_LINELIST: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case D3DPT_LINESTRIP: return VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
    case D3DPT_TRIANGLESTRIP: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP;
    case D3DPT_TRIANGLEFAN: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN;
    default: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    }
}

static float AsFloat(DWORD v)
{
    float f;
    memcpy(&f, &v, 4);
    return f;
}

// ---------------------------------------------------------------------------------------------------------------------
// vertex layouts and shader variants
Layout *Device::GetLayout(Shader &vs, bool up, UINT upStride, bool fade)
{
    const VertexDecl *decl = static_cast<const VertexDecl *>(m_decl);
    uint64_t key = Mix(Mix(vs.m_hash, decl ? decl->m_hash : 0), up ? upStride : 0);
    if (fade)
        key = Mix(key, 0xFADE1A7ull);
    if (!up)
        for (int st = 0; st < 16; ++st)
            key = Mix(key, (uint64_t)m_streams[st].stride << 8 | (uint64_t)st);
    auto it = m_layouts.find(key);
    if (it != m_layouts.end())
        return it->second.get();
    auto le = std::make_unique<Layout>();
    const ShaderInfo &vi = vs.m_info;
    le->variant.inputTypes.assign(vi.inputs.size(), -1);
    for (size_t k = 0; k < vi.inputs.size(); ++k)
    {
        if (!decl)
            break;
        for (const D3DVERTEXELEMENT9 &e : decl->m_elems)
        {
            if (e.Usage != vi.inputs[k].sem.usage || e.UsageIndex != vi.inputs[k].sem.index)
                continue;
            if (g_vk.dbgStream0Only && e.Stream != 0)
                break;
            if (g_vk.dbgPosOnly && e.Usage != D3DDECLUSAGE_POSITION)
                break;
            const VkFormat f = DeclFormat(e.Type);
            if (f == VK_FORMAT_UNDEFINED)
                break;
            VkVertexInputAttributeDescription a = {};
            a.location = (uint32_t)vi.inputs[k].reg;
            a.binding = e.Stream;
            a.format = f;
            a.offset = e.Offset;
            le->attrs.push_back(a);
            le->variant.inputTypes[k] = e.Type;
            le->streamsUsed |= 1u << e.Stream;
            break;
        }
    }
    // (VR arms: the vertex colour, for its alpha, at attribute 15: the fade)
    if (fade && decl)
        for (const D3DVERTEXELEMENT9 &e : decl->m_elems)
            if (e.Usage == D3DDECLUSAGE_COLOR && e.UsageIndex == 0 && DeclFormat(e.Type) != VK_FORMAT_UNDEFINED)
            {
                VkVertexInputAttributeDescription a = {};
                a.location = 15;
                a.binding = e.Stream;
                a.format = DeclFormat(e.Type);
                a.offset = e.Offset;
                le->attrs.push_back(a);
                le->streamsUsed |= 1u << e.Stream;
                le->variant.fadeColor = true;
                break;
            }
    for (uint32_t m = le->streamsUsed; m; m &= m - 1)
    {
        const uint32_t st = (uint32_t)__builtin_ctz(m);
        VkVertexInputBindingDescription b = {};
        b.binding = st;
        b.stride = up ? upStride : m_streams[st].stride;
        b.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
        le->bindings.push_back(b);
    }
    le->hash = HashBytes(le->attrs.data(), le->attrs.size() * sizeof(VkVertexInputAttributeDescription),
                         HashBytes(le->bindings.data(), le->bindings.size() * sizeof(VkVertexInputBindingDescription)));
    Layout *raw = le.get();
    m_layouts[key] = std::move(le);
    static int logged = 0;
    if (g_vk.dumpGlsl && logged++ < 60)
    {
        std::string t = "layout vs " + std::to_string(vs.m_hash) + ":";
        for (size_t k = 0; k < vi.inputs.size(); ++k)
            t += " in(u" + std::to_string(vi.inputs[k].sem.usage) + "." + std::to_string(vi.inputs[k].sem.index) + "->v" +
                 std::to_string(vi.inputs[k].reg) + " t" + std::to_string(raw->variant.inputTypes[k]) + ")";
        if (decl)
            for (const D3DVERTEXELEMENT9 &e : decl->m_elems)
                t += " el(s" + std::to_string(e.Stream) + " +" + std::to_string(e.Offset) + " t" + std::to_string(e.Type) + " u" +
                     std::to_string(e.Usage) + "." + std::to_string(e.UsageIndex) + ")";
        for (const auto &b : raw->bindings)
        {
            const VertexBuffer *vb = static_cast<const VertexBuffer *>(m_streams[b.binding].vb);
            t += " stream" + std::to_string(b.binding) + "(stride " + std::to_string(b.stride) + " off " +
                 std::to_string(m_streams[b.binding].offset) + " size " + std::to_string(vb ? vb->m_b.m_size : 0) + ")";
        }
        Log("%s", t.c_str());
    }
    return raw;
}

std::shared_ptr<ShaderModule> Device::VsModule(Shader &vs, const VertexVariant &v, bool points)
{
    uint64_t key = HashBytes(v.inputTypes.data(), v.inputTypes.size() * sizeof(int), points ? 7 : 3);
    if (v.fadeColor)
        key = Mix(key, 0xFADEC0102ull);
    std::lock_guard<std::mutex> lock(vs.m_mx);
    auto &slot = vs.m_variants[key];
    if (!slot)
        slot = std::make_shared<ShaderModule>();
    return slot;
}

std::shared_ptr<ShaderModule> Device::PsModule(Shader &ps, const PixelVariant &v)
{
    uint64_t key = HashBytes(v.provided.data(), v.provided.size() * sizeof(Semantic), 11);
    key = Mix(Mix(Mix(key, v.depthSamplers), (uint64_t)v.compareSamplers << 20), v.alphaTest ? 1 : 2);
    if (v.fadeDither)
        key = Mix(key, 0xFADED17ull);
    std::lock_guard<std::mutex> lock(ps.m_mx);
    auto &slot = ps.m_variants[key];
    if (!slot)
        slot = std::make_shared<ShaderModule>();
    return slot;
}

// ---------------------------------------------------------------------------------------------------------------------
// textures and samplers
VkSampler Device::SamplerFor(int slot, bool compare)
{
    const auto &st = m_ss[slot];
    const DWORD minF = st[D3DSAMP_MINFILTER], magF = st[D3DSAMP_MAGFILTER], mipF = st[D3DSAMP_MIPFILTER];
    const DWORD aniso = (minF == D3DTEXF_ANISOTROPIC || magF == D3DTEXF_ANISOTROPIC) ? std::clamp<DWORD>(st[D3DSAMP_MAXANISOTROPY], 1, 16) : 1;
    const DWORD border = st[D3DSAMP_BORDERCOLOR];
    const int borderKind = (border >> 24) < 0x80 ? 0 : (border & 0xFFFFFF) > 0x7F7F7F ? 2 : 1;
    const uint64_t key = (uint64_t)(st[D3DSAMP_ADDRESSU] & 7) | (uint64_t)(st[D3DSAMP_ADDRESSV] & 7) << 3 |
                         (uint64_t)(st[D3DSAMP_ADDRESSW] & 7) << 6 | (uint64_t)(minF & 7) << 9 | (uint64_t)(magF & 7) << 12 |
                         (uint64_t)(mipF & 7) << 15 | (uint64_t)aniso << 18 | (uint64_t)borderKind << 23 |
                         (uint64_t)(st[D3DSAMP_MAXMIPLEVEL] & 0xF) << 25 | (uint64_t)compare << 30 |
                         (uint64_t)st[D3DSAMP_MIPMAPLODBIAS] << 32;
    auto it = m_samplers.find(key);
    if (it != m_samplers.end())
        return it->second;
    VkSamplerCreateInfo si = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    si.magFilter = magF == D3DTEXF_POINT || magF == D3DTEXF_NONE ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    si.minFilter = minF == D3DTEXF_POINT || minF == D3DTEXF_NONE ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    si.mipmapMode = mipF == D3DTEXF_LINEAR ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    si.addressModeU = AddressMode(st[D3DSAMP_ADDRESSU]);
    si.addressModeV = AddressMode(st[D3DSAMP_ADDRESSV]);
    si.addressModeW = AddressMode(st[D3DSAMP_ADDRESSW]);
    si.mipLodBias = std::clamp(AsFloat(st[D3DSAMP_MIPMAPLODBIAS]), -15.0f, 15.0f);
    si.anisotropyEnable = aniso > 1 ? VK_TRUE : VK_FALSE;
    si.maxAnisotropy = (float)aniso;
    si.minLod = (float)st[D3DSAMP_MAXMIPLEVEL];
    si.maxLod = mipF == D3DTEXF_NONE ? si.minLod + 0.25f : VK_LOD_CLAMP_NONE;
    si.borderColor = borderKind == 0 ? VK_BORDER_COLOR_FLOAT_TRANSPARENT_BLACK
                     : borderKind == 1 ? VK_BORDER_COLOR_FLOAT_OPAQUE_BLACK : VK_BORDER_COLOR_FLOAT_OPAQUE_WHITE;
    if (compare)
    {
        si.compareEnable = VK_TRUE;
        si.compareOp = VK_COMPARE_OP_LESS_OR_EQUAL;
        si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        si.maxLod = si.minLod + 0.25f;
    }
    VkSampler s = VK_NULL_HANDLE;
    vkCreateSampler(g_vk.dev, &si, nullptr, &s);
    m_samplers[key] = s;
    return s;
}

static Image *ImageOf(IDirect3DBaseTexture9 *t, D3DFORMAT *fmt)
{
    if (!t)
        return nullptr;
    switch (t->GetType())
    {
    case D3DRTYPE_TEXTURE:
    {
        auto *x = static_cast<Texture *>(static_cast<IDirect3DTexture9 *>(t));
        *fmt = x->m_format;
        return x->m_img.get();
    }
    case D3DRTYPE_CUBETEXTURE:
    {
        auto *x = static_cast<CubeTexture *>(static_cast<IDirect3DCubeTexture9 *>(t));
        *fmt = x->m_format;
        return x->m_img.get();
    }
    case D3DRTYPE_VOLUMETEXTURE:
    {
        auto *x = static_cast<VolumeTexture *>(static_cast<IDirect3DVolumeTexture9 *>(t));
        *fmt = x->m_format;
        return x->m_img.get();
    }
    default: return nullptr;
    }
}

// the view a sampler slot reads (a dummy when nothing usable is bound); want: 2 2D, 3 cube, 4 volume
VkImageView Device::TextureView(int slot, int want, bool *depth, D3DFORMAT *fmt, Image **used)
{
    *depth = false;
    *fmt = D3DFMT_UNKNOWN;
    Image *img = ImageOf(m_tex[slot], fmt);
    if (img)
    {
        const VkImageViewType vt = img->viewType;
        const bool match = want == 3 ? vt == VK_IMAGE_VIEW_TYPE_CUBE : want == 4 ? vt == VK_IMAGE_VIEW_TYPE_3D : vt == VK_IMAGE_VIEW_TYPE_2D;
        if (match && img->samples == 1)
        {
            *depth = img->depth;
            MarkUsed(img);
            if (used)
                *used = img;
            return img->SampleView(m_ss[slot][D3DSAMP_SRGBTEXTURE] != 0);
        }
    }
    Image *d = want == 3 ? m_dummyCube.get() : want == 4 ? m_dummy3D.get() : m_dummy2D.get();
    MarkUsed(d);
    if (used)
        *used = d;
    return d->SampleView(false);
}

// ---------------------------------------------------------------------------------------------------------------------
// dynamic state (everything but shaders, layout, blend and formats)
void Device::SetDynamicState(D3DPRIMITIVETYPE type)
{
    // every value first, then only the groups that differ from what this command buffer already has (m_dyn; cleared
    // with m_dynValid when a new command buffer, rendering scope or another pipeline may have changed them): the full
    // set of ~20 vkCmdSet* calls went into every one of 5,000+ draws a frame
    VkCommandBuffer cb = m_cur->main;
    DynState d;
    memset(&d, 0, sizeof(d));
    d.vp.x = (float)m_vp.X;
    d.vp.width = std::max(1.0f, (float)m_vp.Width);
    // y up like Direct3D: the negative height flips Vulkan's
    d.vp.y = (float)m_vp.Y + (float)m_vp.Height;
    d.vp.height = -std::max(1.0f, (float)m_vp.Height);
    d.vp.minDepth = m_vp.MinZ;
    d.vp.maxDepth = m_vp.MaxZ;
    d.sc = { { 0, 0 }, m_passExtent };
    if (m_rs[D3DRS_SCISSORTESTENABLE] && !g_vk.dbgNoScissor)
    {
        const LONG x0 = std::clamp<LONG>(m_scissor.left, 0, (LONG)m_passExtent.width);
        const LONG y0 = std::clamp<LONG>(m_scissor.top, 0, (LONG)m_passExtent.height);
        const LONG x1 = std::clamp<LONG>(m_scissor.right, x0, (LONG)m_passExtent.width);
        const LONG y1 = std::clamp<LONG>(m_scissor.bottom, y0, (LONG)m_passExtent.height);
        d.sc = { { x0, y0 }, { (uint32_t)(x1 - x0), (uint32_t)(y1 - y0) } };
    }
    d.topology = Topology(type);
    const DWORD cull = m_rs[D3DRS_CULLMODE];
    d.cull = g_vk.dbgNoCull ? VK_CULL_MODE_NONE
             : cull == D3DCULL_CCW ? VK_CULL_MODE_BACK_BIT : cull == D3DCULL_CW ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_NONE;
    const bool hasDepth = m_passDepth != VK_FORMAT_UNDEFINED;
    const bool depthTest = hasDepth && m_rs[D3DRS_ZENABLE] != D3DZB_FALSE;
    d.depthTest = depthTest;
    d.depthWrite = depthTest && m_rs[D3DRS_ZWRITEENABLE];
    const bool worldLit = g_vk.dbgWorldAlways && m_streams[0].stride == 44 && m_rt[0] &&
                          m_rt[0]->m_format != D3DFMT_R32F;
    d.depthCompare = g_vk.dbgNoDepth || worldLit ? VK_COMPARE_OP_ALWAYS : CompareOp(m_rs[D3DRS_ZFUNC]);
    const bool stencil = hasDepth && m_depth && m_depth->m_img && m_depth->m_img->stencil && m_rs[D3DRS_STENCILENABLE];
    d.stencil = stencil;
    if (stencil)
    {
        const bool twoSided = m_rs[D3DRS_TWOSIDEDSTENCILMODE] != 0;
        d.front[0] = StencilOp(m_rs[D3DRS_STENCILFAIL]);
        d.front[1] = StencilOp(m_rs[D3DRS_STENCILPASS]);
        d.front[2] = StencilOp(m_rs[D3DRS_STENCILZFAIL]);
        d.front[3] = CompareOp(m_rs[D3DRS_STENCILFUNC]);
        if (twoSided)
        {
            d.back[0] = StencilOp(m_rs[D3DRS_CCW_STENCILFAIL]);
            d.back[1] = StencilOp(m_rs[D3DRS_CCW_STENCILPASS]);
            d.back[2] = StencilOp(m_rs[D3DRS_CCW_STENCILZFAIL]);
            d.back[3] = CompareOp(m_rs[D3DRS_CCW_STENCILFUNC]);
        }
        else
            memcpy(d.back, d.front, sizeof(d.front));
        d.stencilMasks[0] = m_rs[D3DRS_STENCILMASK] & 0xFF;
        d.stencilMasks[1] = m_rs[D3DRS_STENCILWRITEMASK] & 0xFF;
        d.stencilMasks[2] = m_rs[D3DRS_STENCILREF] & 0xFF;
    }
    const float bias = AsFloat(m_rs[D3DRS_DEPTHBIAS]), slope = AsFloat(m_rs[D3DRS_SLOPESCALEDEPTHBIAS]);
    d.biasOn = bias != 0.0f || slope != 0.0f;
    if (d.biasOn)
    {
        // Direct3D 9's bias is in depth units; Vulkan's in steps of the format
        const float scale = m_passDepth == VK_FORMAT_D16_UNORM ? 65535.0f : m_passDepth == VK_FORMAT_D24_UNORM_S8_UINT ? 16777215.0f : 8388608.0f;
        d.bias[0] = bias * scale;
        d.bias[1] = slope;
    }
    const DWORD bf = m_rs[D3DRS_BLENDFACTOR];
    d.blend[0] = ((bf >> 16) & 0xFF) / 255.0f;
    d.blend[1] = ((bf >> 8) & 0xFF) / 255.0f;
    d.blend[2] = (bf & 0xFF) / 255.0f;
    d.blend[3] = ((bf >> 24) & 0xFF) / 255.0f;

    const bool all = !m_dynValid;
    const DynState &o = m_dyn;
    auto diff = [&](const void *a, const void *b, size_t n) { return all || memcmp(a, b, n) != 0; };
    if (diff(&d.vp, &o.vp, sizeof(d.vp)))
        FlushDraw(), vkCmdSetViewport(cb, 0, 1, &d.vp);
    if (diff(&d.sc, &o.sc, sizeof(d.sc)))
        FlushDraw(), vkCmdSetScissor(cb, 0, 1, &d.sc);
    if (all || d.topology != o.topology)
        FlushDraw(), vkCmdSetPrimitiveTopology(cb, d.topology);
    if (all || d.cull != o.cull)
        FlushDraw(), vkCmdSetCullMode(cb, d.cull);
    if (all)
    {
        FlushDraw(), vkCmdSetFrontFace(cb, VK_FRONT_FACE_CLOCKWISE);
        FlushDraw(), vkCmdSetDepthBoundsTestEnable(cb, VK_FALSE);
        FlushDraw(), vkCmdSetPrimitiveRestartEnable(cb, VK_FALSE);
    }
    if (all || d.depthTest != o.depthTest)
        FlushDraw(), vkCmdSetDepthTestEnable(cb, d.depthTest);
    if (all || d.depthWrite != o.depthWrite)
        FlushDraw(), vkCmdSetDepthWriteEnable(cb, d.depthWrite);
    if (all || d.depthCompare != o.depthCompare)
        FlushDraw(), vkCmdSetDepthCompareOp(cb, d.depthCompare);
    if (all || d.stencil != o.stencil)
        FlushDraw(), vkCmdSetStencilTestEnable(cb, d.stencil);
    if (d.stencil && (all || !o.stencil || memcmp(d.front, o.front, sizeof(d.front)) || memcmp(d.back, o.back, sizeof(d.back)) ||
                      memcmp(d.stencilMasks, o.stencilMasks, sizeof(d.stencilMasks))))
    {
        FlushDraw(), vkCmdSetStencilOp(cb, VK_STENCIL_FACE_FRONT_BIT, (VkStencilOp)d.front[0], (VkStencilOp)d.front[1],
                          (VkStencilOp)d.front[2], (VkCompareOp)d.front[3]);
        FlushDraw(), vkCmdSetStencilOp(cb, VK_STENCIL_FACE_BACK_BIT, (VkStencilOp)d.back[0], (VkStencilOp)d.back[1],
                          (VkStencilOp)d.back[2], (VkCompareOp)d.back[3]);
        FlushDraw(), vkCmdSetStencilCompareMask(cb, VK_STENCIL_FACE_FRONT_AND_BACK, d.stencilMasks[0]);
        FlushDraw(), vkCmdSetStencilWriteMask(cb, VK_STENCIL_FACE_FRONT_AND_BACK, d.stencilMasks[1]);
        FlushDraw(), vkCmdSetStencilReference(cb, VK_STENCIL_FACE_FRONT_AND_BACK, d.stencilMasks[2]);
    }
    if (all || d.biasOn != o.biasOn)
        FlushDraw(), vkCmdSetDepthBiasEnable(cb, d.biasOn);
    if (d.biasOn && (all || !o.biasOn || memcmp(d.bias, o.bias, sizeof(d.bias))))
        FlushDraw(), vkCmdSetDepthBias(cb, d.bias[0], 0.0f, d.bias[1]);
    if (diff(d.blend, o.blend, sizeof(d.blend)))
        FlushDraw(), vkCmdSetBlendConstants(cb, d.blend);
    if (!d.stencil && o.stencil)
        memcpy(d.front, o.front, sizeof(d.front) * 2 + sizeof(d.stencilMasks)); // the last values set stay in force
    if (!d.biasOn && o.biasOn)
        memcpy(d.bias, o.bias, sizeof(d.bias));
    memcpy(&m_dyn, &d, sizeof(d));
    m_dynValid = true;
}

// the constants' memory: a chunk with room for a whole draw's constants (worst case), a new / recycled one when the
// current chunk is full. A new chunk means every constant block is copied again (the bound set's offsets are relative
// to its chunk's buffer).
bool Device::UboReserve(VkDeviceSize worst)
{
    constexpr VkDeviceSize kSize = 4ull << 20;
    if (m_uboCur && m_uboCur->used + worst <= m_uboCur->b.size)
        return true;
    const uint64_t done = PollCompleted();
    UboChunk *next = nullptr;
    for (auto &c : m_uboChunks)
        if (c.get() != m_uboCur && c->lastUse <= done)
        {
            next = c.get();
            break;
        }
    if (!next)
    {
        if (!m_uboPool)
        {
            VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 5 * 256 };
            VkDescriptorPoolCreateInfo pi = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
            pi.maxSets = 256;
            pi.poolSizeCount = 1;
            pi.pPoolSizes = &ps;
            if (vkCreateDescriptorPool(g_vk.dev, &pi, nullptr, &m_uboPool) != VK_SUCCESS)
                return false;
        }
        auto c = std::make_unique<UboChunk>();
        if (!CreateBuffer(kSize, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, true, c->b))
            return false;
        VkDescriptorSetAllocateInfo ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
        ai.descriptorPool = m_uboPool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &g_vk.uboSetLayout;
        if (vkAllocateDescriptorSets(g_vk.dev, &ai, &c->set) != VK_SUCCESS)
        {
            DestroyBuffer(c->b);
            return false;
        }
        // each binding's range is the block its shaders declare; the dynamic offset picks the draw's copy
        const VkDeviceSize ranges[5] = { sizeof(m_vsF), sizeof(int) * 4 * 32, sizeof(m_driver), sizeof(m_psF),
                                         sizeof(int) * 4 * 32 };
        VkDescriptorBufferInfo bi[5];
        VkWriteDescriptorSet w[5];
        for (int k = 0; k < 5; ++k)
        {
            bi[k] = { c->b.buf, 0, ranges[k] };
            w[k] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
            w[k].dstSet = c->set;
            w[k].dstBinding = (uint32_t)k; // kBindVsConstF .. kBindPsConstIB are 0..4
            w[k].descriptorCount = 1;
            w[k].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
            w[k].pBufferInfo = &bi[k];
        }
        vkUpdateDescriptorSets(g_vk.dev, 5, w, 0, nullptr);
        next = c.get();
        m_uboChunks.push_back(std::move(c));
    }
    next->used = 0;
    m_uboCur = next;
    // the offsets in force point into the old chunk: everything is copied again into this one
    m_dirtyVsF = m_dirtyPsF = m_dirtyVsIB = m_dirtyPsIB = m_dirtyDriver = true;
    m_uboRows[0] = m_uboRows[1] = 0;
    return true;
}

// set 1 for a combination of textures and samplers: the cached one, or a new one written from the draw's writes
VkDescriptorSet Device::BindTextureSet(const TexKey &key, const VkWriteDescriptorSet *writes, uint32_t n)
{
    const size_t used = offsetof(TexKey, e) + sizeof(TexKey::Entry) * (size_t)(__builtin_popcount(key.ps) + __builtin_popcount(key.vs));
    // the key is whole 8-byte words: hashed a word at a time (the byte-at-a-time hash and a compare of all 20
    // entries were ~3% of the Steam Frame's render thread), compared over the entries in use (same masks, same size)
    const size_t bytes = std::min(used, sizeof(key));
    static_assert(offsetof(TexKey, e) == 8 && sizeof(TexKey::Entry) % 8 == 0, "TexKey is whole words");
    uint64_t h = 0x7e5;
    {
        const uint64_t *w = reinterpret_cast<const uint64_t *>(&key);
        for (size_t i = 0, nw = bytes / 8; i < nw; ++i)
        {
            h = (h ^ w[i]) * 0x9E3779B97F4A7C15ull;
            h ^= h >> 29;
        }
    }
    auto range = m_texSets.equal_range(h);
    for (auto it = range.first; it != range.second; ++it)
        if (memcmp(&it->second.key, &key, bytes) == 0)
            return it->second.set;
    constexpr uint32_t kSets = 4096;
    if (!m_texPool || m_texPoolUsed >= kSets)
    {
        if (m_texPool)
        {
            // full: retired once the GPU is past the submission being recorded (its sets may be bound there)
            const VkDescriptorPool old = m_texPool;
            DeferDestroy([old] { vkDestroyDescriptorPool(g_vk.dev, old, nullptr); }, g_recording.load());
            m_texSets.clear();
            Log("texture descriptor sets: %u made, a new pool", m_texPoolUsed);
        }
        VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kSets * 20 };
        VkDescriptorPoolCreateInfo pi = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
        pi.maxSets = kSets;
        pi.poolSizeCount = 1;
        pi.pPoolSizes = &ps;
        m_texPool = VK_NULL_HANDLE;
        m_texPoolUsed = 0;
        if (vkCreateDescriptorPool(g_vk.dev, &pi, nullptr, &m_texPool) != VK_SUCCESS)
            return VK_NULL_HANDLE;
    }
    VkDescriptorSetAllocateInfo ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    ai.descriptorPool = m_texPool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &g_vk.setLayout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (vkAllocateDescriptorSets(g_vk.dev, &ai, &set) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    ++m_texPoolUsed;
    VkWriteDescriptorSet w[20];
    for (uint32_t i = 0; i < n && i < 20; ++i)
    {
        w[i] = writes[i];
        w[i].dstSet = set;
    }
    vkUpdateDescriptorSets(g_vk.dev, std::min(n, 20u), w, 0, nullptr);
    m_texSets.emplace(h, TexSet{ key, set });
    return set;
}

// constants (when they changed: set 0, new offsets) and the textures the shaders read (when they changed: set 1)
void Device::PushConstantsAndTextures(const ShaderInfo &vi, const ShaderInfo &pi, bool)
{
    const uint32_t psUsed = pi.samplersUsed & 0xFFFF, vsUsed = vi.samplersUsed & 0xF;
    // float constants: only the registers the shaders read are copied (the engine changes constants on nearly every
    // draw, and the whole 4 KB + 3.5 KB arrays were copied each time). A shader reading more registers than the last
    // copy holds makes a new copy even when nothing changed.
    const uint32_t vsRows = (uint32_t)std::max(vi.maxConstF + 1, 0), psRows = (uint32_t)std::max(pi.maxConstF + 1, 0);
    if (vsRows > m_uboRows[0])
        m_dirtyVsF = true;
    if (psRows > m_uboRows[1])
        m_dirtyPsF = true;

    uint64_t sp = ProfTicks();
    const bool uboDirty = m_dirtyVsF || m_dirtyPsF || m_dirtyVsIB || m_dirtyPsIB || m_dirtyDriver;
    if (uboDirty || !m_uboBound)
    {
        const VkDeviceSize align = std::max<VkDeviceSize>(16, g_vk.props.limits.minUniformBufferOffsetAlignment);
        // the worst case of one draw: every block in full plus alignment, and a whole block's range past the last offset
        const VkDeviceSize worst = sizeof(m_vsF) + sizeof(m_psF) + 3 * 512 + 6 * align + sizeof(m_vsF);
        if (!UboReserve(worst))
            return;
        UboChunk &c = *m_uboCur;
        c.lastUse = g_recording.load();
        auto upload = [&](int k, const void *data, size_t copied) {
            const VkDeviceSize off = (c.used + align - 1) / align * align;
            memcpy(c.b.ptr + off, data, copied);
            c.used = off + copied;
            m_uboOff[k] = (uint32_t)off;
        };
        if (m_dirtyVsF)
        {
            upload(0, m_vsF, std::max<size_t>(16, (size_t)vsRows * 16));
            m_uboRows[0] = vsRows;
        }
        if (m_dirtyPsF)
        {
            upload(3, m_psF, std::max<size_t>(16, (size_t)psRows * 16));
            m_uboRows[1] = psRows;
        }
        if (m_dirtyVsIB || m_dirtyPsIB)
        {
            struct IB
            {
                int i[16][4];
                int b[16][4];
            } ib[2];
            for (int s = 0; s < 2; ++s)
            {
                memcpy(ib[s].i, s ? m_psI : m_vsI, sizeof(ib[s].i));
                for (int k = 0; k < 16; ++k)
                    ib[s].b[k][0] = ib[s].b[k][1] = ib[s].b[k][2] = ib[s].b[k][3] = (s ? m_psB[k] : m_vsB[k]) ? 1 : 0;
            }
            if (m_dirtyVsIB)
                upload(1, &ib[0], sizeof(IB));
            if (m_dirtyPsIB)
                upload(4, &ib[1], sizeof(IB));
        }
        if (m_dirtyDriver)
        {
            // Direct3D 9 pixel centres: geometry half a pixel right and down of Vulkan's (in clip space, where +y is up
            // on screen through the flipped viewport), with DXVK's small bias. It was half a pixel up and left: a pixel
            // off in full-size passes, and in the quarter / eighth-size bloom passes several screen pixels (misaligned
            // bloom).
            constexpr float cf = 2.0f * (0.5f - 1.0f / 128.0f);
            m_driver.halfPixel[0] = m_vp.Width ? cf / (float)m_vp.Width : 0.0f;
            m_driver.halfPixel[1] = m_vp.Height ? -cf / (float)m_vp.Height : 0.0f;
            m_driver.alphaRef = (m_rs[D3DRS_ALPHAREF] & 0xFF) / 255.0f;
            m_driver.alphaFunc = m_rs[D3DRS_ALPHATESTENABLE] ? (int)m_rs[D3DRS_ALPHAFUNC] : 8;
            upload(2, &m_driver, sizeof(m_driver));
        }
        m_dirtyVsF = m_dirtyPsF = m_dirtyVsIB = m_dirtyPsIB = m_dirtyDriver = false;
        vkCmdBindDescriptorSets(Cmd(), VK_PIPELINE_BIND_POINT_GRAPHICS, g_vk.pipelineLayout, 0, 1, &c.set, 5,
                                m_uboOff);
        m_uboBound = true;
    }
    {
        const uint64_t n = ProfTicks();
        m_prof[6] += n - sp;
        sp = n;
    }

    // textures: a new set 1 when one the shaders read changed, a slot is read that the bound set does not carry, or the
    // set was disturbed (a new command buffer, another pipeline layout). The set carries every sampler the current
    // shaders read, from the cache when that combination was seen before.
    const bool texDirty = (m_dirtyTex & (psUsed | vsUsed << 16)) != 0 || (psUsed & ~m_pushedPs) != 0 ||
                          (vsUsed & ~m_pushedVs) != 0 || !m_texPushed;
    if (!texDirty)
    {
        // the same descriptors stay in force: keep what they read alive
        for (uint32_t m = psUsed; m; m &= m - 1)
            MarkUsed(m_lastTexImg[__builtin_ctz(m)]);
        for (uint32_t m = vsUsed; m; m &= m - 1)
            MarkUsed(m_lastTexImg[16 + __builtin_ctz(m)]);
        m_prof[7] += ProfTicks() - sp;
        return;
    }
    VkWriteDescriptorSet w[20];
    uint32_t nw = 0;
    auto tex = [&](int slot, uint32_t binding, int want, bool compareWanted) {
        if (m_dirtyTex & (1u << slot))
        {
            m_pushedWant[slot] = want;
            bool depth;
            D3DFORMAT fmt;
            Image *used = nullptr;
            VkImageView v = TextureView(slot, want, &depth, &fmt, &used);
            const bool compare = compareWanted;
            if (compare && !depth)
            {
                // a shadow comparison on something not a depth texture: compare against the far-depth dummy
                v = m_dummyDepth->SampleView(false);
                used = m_dummyDepth.get();
                MarkUsed(used);
            }
            m_lastTex[slot] = { SamplerFor(slot, compare), v, VK_IMAGE_LAYOUT_GENERAL };
            m_lastTexImg[slot] = used;
            m_dirtyTex &= ~(1u << slot);
        }
        else
            MarkUsed(m_lastTexImg[slot]);
        VkWriteDescriptorSet &x = w[nw++];
        x = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
        x.dstBinding = binding;
        x.descriptorCount = 1;
        x.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        x.pImageInfo = &m_lastTex[slot];
    };
    for (uint32_t m = psUsed; m; m &= m - 1)
    {
        const int k = __builtin_ctz(m);
        D3DFORMAT fmt;
        Image *img = ImageOf(m_tex[k], &fmt);
        const bool compare = img && img->depth && pi.samplerType[k] == 2 && IsShadowFormat(fmt);
        tex(k, kBindPsSampler0 + k, pi.samplerType[k] ? pi.samplerType[k] : 2, compare);
    }
    for (uint32_t m = vsUsed; m; m &= m - 1)
    {
        const int k = __builtin_ctz(m);
        tex(16 + k, kBindVsSampler0 + k, vi.samplerType[k] ? vi.samplerType[k] : 2, false);
    }
    m_pushedPs = psUsed;
    m_pushedVs = vsUsed;
    {
        const uint64_t n = ProfTicks();
        m_prof[7] += n - sp;
        sp = n;
    }
    if (nw)
    {
        TexKey key; // only the entries in use are filled, hashed and compared
        key.ps = psUsed;
        key.vs = vsUsed;
        uint32_t e = 0;
        for (uint32_t m = psUsed; m; m &= m - 1)
        {
            const int k = __builtin_ctz(m);
            key.e[e++] = { m_lastTexImg[k] ? m_lastTexImg[k]->uid : 0, m_lastTex[k].imageView, m_lastTex[k].sampler };
        }
        for (uint32_t m = vsUsed; m; m &= m - 1)
        {
            const int k = 16 + __builtin_ctz(m);
            key.e[e++] = { m_lastTexImg[k] ? m_lastTexImg[k]->uid : 0, m_lastTex[k].imageView, m_lastTex[k].sampler };
        }
        const VkDescriptorSet set = BindTextureSet(key, w, nw);
        if (set)
            vkCmdBindDescriptorSets(Cmd(), VK_PIPELINE_BIND_POINT_GRAPHICS, g_vk.pipelineLayout, 1, 1, &set, 0,
                                    nullptr);
    }
    m_texPushed = true;
    m_prof[8] += ProfTicks() - sp;
    m_profPushes += nw ? 1 : 0;
    m_profWrites += nw;
}

// ---------------------------------------------------------------------------------------------------------------------
// draws
HRESULT STDMETHODCALLTYPE Device::DrawPrimitive(D3DPRIMITIVETYPE t, UINT start, UINT prims)
{
    return Draw(t, start, prims, false, 0, 0, 0, nullptr, 0, nullptr, D3DFMT_UNKNOWN);
}
HRESULT STDMETHODCALLTYPE Device::DrawIndexedPrimitive(D3DPRIMITIVETYPE t, INT base, UINT, UINT, UINT start, UINT prims)
{
    return Draw(t, 0, prims, true, base, start, 0, nullptr, 0, nullptr, D3DFMT_UNKNOWN);
}
HRESULT STDMETHODCALLTYPE Device::DrawPrimitiveUP(D3DPRIMITIVETYPE t, UINT prims, const void *data, UINT stride)
{
    return Draw(t, 0, prims, false, 0, 0, stride, data, VertexCount(t, prims), nullptr, D3DFMT_UNKNOWN);
}
HRESULT STDMETHODCALLTYPE Device::DrawIndexedPrimitiveUP(D3DPRIMITIVETYPE t, UINT minIdx, UINT count, UINT prims,
                                                         const void *idx, D3DFORMAT idxFmt, const void *data, UINT stride)
{
    return Draw(t, 0, prims, true, 0, 0, stride, data, minIdx + count, idx, idxFmt);
}

// fixed function (the engine draws with shaders; the ImGui overlay and the theater's video screen do not): an FVF with a
// position (XYZ, or XYZRHW already on screen), an optional vertex colour and texture coordinates, drawn with stage 0's
// MODULATE / SELECTARG1 through the built-in shaders in vk_ffshaders.h. No lighting, fog or further stages.
HRESULT Device::DrawFixedFunction(D3DPRIMITIVETYPE type, UINT startVertex, UINT primCount, bool indexed, INT baseVertex,
                                  UINT startIndex, UINT upStride, const void *upVerts, UINT upVertCount,
                                  const void *upIndices, D3DFORMAT upIndexFormat)
{
    const DWORD fvf = m_fvf;
    const DWORD posKind = fvf & D3DFVF_POSITION_MASK;
    if (posKind != D3DFVF_XYZ && posKind != D3DFVF_XYZRHW)
        return D3D_OK;
    const bool hasColor = (fvf & D3DFVF_DIFFUSE) != 0;
    const int ntex = (int)((fvf & D3DFVF_TEXCOUNT_MASK) >> D3DFVF_TEXCOUNT_SHIFT);
    IDirect3DVertexDeclaration9 *&decl = m_ffDecls[fvf];
    if (!decl)
    {
        std::vector<D3DVERTEXELEMENT9> el;
        WORD off = 0;
        el.push_back({ 0, off, D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 });
        off += posKind == D3DFVF_XYZRHW ? 16 : 12;
        if (fvf & D3DFVF_NORMAL)
            off += 12;
        if (fvf & D3DFVF_PSIZE)
            off += 4;
        if (hasColor)
        {
            el.push_back({ 0, off, D3DDECLTYPE_D3DCOLOR, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR, 0 });
            off += 4;
        }
        if (fvf & D3DFVF_SPECULAR)
            off += 4;
        if (ntex > 0)
        {
            // D3DFVF_TEXCOORDSIZE of set 0: 0 = 2 floats, 1 = 3, 2 = 4, 3 = 1
            static const BYTE kTypes[4] = { D3DDECLTYPE_FLOAT2, D3DDECLTYPE_FLOAT3, D3DDECLTYPE_FLOAT4, D3DDECLTYPE_FLOAT1 };
            el.push_back({ 0, off, kTypes[(fvf >> 16) & 3], D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 });
        }
        el.push_back(D3DDECL_END());
        if (FAILED(CreateVertexDeclaration(el.data(), &decl)))
            decl = nullptr;
    }
    if (!m_ffVs[0])
    {
        CreateVertexShader((const DWORD *)ff::kVsNoColor, &m_ffVs[0]);
        CreateVertexShader((const DWORD *)ff::kVsColor, &m_ffVs[1]);
        CreatePixelShader((const DWORD *)ff::kPsColor, &m_ffPs[0]);
        CreatePixelShader((const DWORD *)ff::kPsTex, &m_ffPs[1]);
        CreatePixelShader((const DWORD *)ff::kPsTexColor, &m_ffPs[2]);
    }
    if (!decl || !m_ffVs[0] || !m_ffVs[1] || !m_ffPs[0] || !m_ffPs[1] || !m_ffPs[2])
        return D3D_OK;
    // stage 0: the texture and / or the vertex colour
    const DWORD op = m_tss[0][D3DTSS_COLOROP];
    const DWORD arg1 = m_tss[0][D3DTSS_COLORARG1] & D3DTA_SELECTMASK;
    const DWORD arg2 = m_tss[0][D3DTSS_COLORARG2] & D3DTA_SELECTMASK;
    int psKind = 2;
    if (ntex == 0 || !m_tex[0] || op == D3DTOP_DISABLE)
        psKind = 0;
    else if ((op == D3DTOP_SELECTARG1 && arg1 == D3DTA_TEXTURE) || (op == D3DTOP_SELECTARG2 && arg2 == D3DTA_TEXTURE))
        psKind = 1;
    else if ((op == D3DTOP_SELECTARG1 && arg1 != D3DTA_TEXTURE) || (op == D3DTOP_SELECTARG2 && arg2 != D3DTA_TEXTURE))
        psKind = 0;
    // c0..c3: the matrix's columns (o.x = dot(v, c0)); c4: the colour without a vertex colour
    float c[5][4] = {};
    if (posKind == D3DFVF_XYZRHW)
    {
        // screen positions back to Direct3D 9 clip space (the shader adds the half-pixel offset as for any draw)
        const float w = m_vp.Width ? (float)m_vp.Width : 1.0f, h = m_vp.Height ? (float)m_vp.Height : 1.0f;
        c[0][0] = 2.0f / w;
        c[0][3] = -(float)m_vp.X * 2.0f / w - 1.0f;
        c[1][1] = -2.0f / h;
        c[1][3] = 1.0f + (float)m_vp.Y * 2.0f / h;
        c[2][2] = 1.0f;
        c[3][3] = 1.0f;
    }
    else
    {
        auto mul = [](const D3DMATRIX &a, const D3DMATRIX &b) {
            D3DMATRIX r = {};
            for (int i = 0; i < 4; ++i)
                for (int j = 0; j < 4; ++j)
                    for (int k = 0; k < 4; ++k)
                        r.m[i][j] += a.m[i][k] * b.m[k][j];
            return r;
        };
        const D3DMATRIX m = mul(mul(m_xf[0], m_xf[1]), m_xf[2]);
        for (int i = 0; i < 4; ++i)
            for (int k = 0; k < 4; ++k)
                c[i][k] = m.m[k][i];
    }
    c[4][0] = c[4][1] = c[4][2] = c[4][3] = 1.0f;

    IDirect3DVertexShader9 *const svs = m_vs;
    IDirect3DPixelShader9 *const sps = m_ps;
    IDirect3DVertexDeclaration9 *const sdecl = m_decl;
    float saved[5][4];
    memcpy(saved, m_vsF, sizeof(saved));
    m_vs = m_ffVs[hasColor ? 1 : 0];
    m_ps = m_ffPs[psKind];
    m_decl = decl;
    memcpy(m_vsF, c, sizeof(c));
    m_dirtyVsF = true;
    const HRESULT hr = Draw(type, startVertex, primCount, indexed, baseVertex, startIndex, upStride, upVerts, upVertCount,
                            upIndices, upIndexFormat);
    m_vs = svs;
    m_ps = sps;
    m_decl = sdecl;
    memcpy(m_vsF, saved, sizeof(saved));
    m_dirtyVsF = true;
    return hr;
}

HRESULT Device::Draw(D3DPRIMITIVETYPE type, UINT startVertex, UINT primCount, bool indexed, INT baseVertex,
                     UINT startIndex, UINT upStride, const void *upVerts, UINT upVertCount, const void *upIndices,
                     D3DFORMAT upIndexFormat)
{
    // frame stats: the CPU time draws take here (the outermost call: fixed function draws call in again)
    const bool outer = m_drawDepth++ == 0;
    NoteDrawCrumb();
    const uint64_t t0 = outer && g_vkDrawProf ? ProfNs() : 0;
    const HRESULT hr = DrawImpl(type, startVertex, primCount, indexed, baseVertex, startIndex, upStride, upVerts,
                                upVertCount, upIndices, upIndexFormat);
    --m_drawDepth;
    if (outer && g_vkDrawProf)
        m_drawNs += ProfNs() - t0;
    return hr;
}

HRESULT Device::DrawImpl(D3DPRIMITIVETYPE type, UINT startVertex, UINT primCount, bool indexed, INT baseVertex,
                         UINT startIndex, UINT upStride, const void *upVerts, UINT upVertCount, const void *upIndices,
                         D3DFORMAT upIndexFormat)
{
    // where a draw's CPU time goes (frame stats: the device lock, the pipeline choice, the dynamic state, constants and
    // textures, vertices / indices and the draw itself), in CPU clock ticks
    const uint64_t pt0 = ProfTicks();
    DEVLOCK;
    m_prof[0] += ProfTicks() - pt0;
    uint64_t pt = ProfTicks();
    if (g_vk.dumpGlsl && (m_frame == 1200 || m_frame == 1201))
    {
        // debug: every draw call of one frame by stream layout, before any early return (printed on the next frame)
        static std::map<std::string, int> calls;
        static bool printed = false;
        if (m_frame == 1200)
        {
            char k[200];
            snprintf(k, sizeof(k), "rt %08x | s0 %u s1 %d s2 %d s3 %d | vs %d ps %d prims %d indexed %d up %d",
                     m_rt[0] ? (unsigned)m_rt[0]->m_format : 0u, m_streams[0].stride,
                     m_streams[1].vb ? (int)m_streams[1].stride : -1, m_streams[2].vb ? (int)m_streams[2].stride : -1,
                     m_streams[3].vb ? (int)m_streams[3].stride : -1, m_vs != nullptr, m_ps != nullptr, primCount > 0,
                     indexed, upVerts != nullptr);
            ++calls[k];
        }
        else if (!printed)
        {
            printed = true;
            for (const auto &kv : calls)
                Log("calls x%d: %s", kv.second, kv.first.c_str());
        }
    }
    // the RESZ depth resolve (R_ResolveIntZ_PC): a point drawn with D3DRS_POINTSIZE = RESZ copies the depth buffer into
    // the INTZ texture at sampler 0; the point drawn just before (size 0) only arms it
    if (upVerts && type == D3DPT_POINTLIST && primCount == 1)
    {
        const DWORD ps = m_rs[D3DRS_POINTSIZE];
        if (ps == 0x7FA05000u || ps == 0x7FA00000u)
        {
            if (m_tex[0] && m_tex[0]->GetType() == D3DRTYPE_TEXTURE)
                ResolveDepthTo(static_cast<Texture *>(static_cast<IDirect3DTexture9 *>(m_tex[0])));
            return D3D_OK;
        }
        if (ps == 0u && m_tex[0] && m_tex[0]->GetType() == D3DRTYPE_TEXTURE &&
            static_cast<Texture *>(static_cast<IDirect3DTexture9 *>(m_tex[0]))->m_format == (D3DFORMAT)MAKEFOURCC('I', 'N', 'T', 'Z'))
            return D3D_OK;
    }
    if (primCount && !m_vs && !m_ps && m_fvf)
        return DrawFixedFunction(type, startVertex, primCount, indexed, baseVertex, startIndex, upStride, upVerts,
                                 upVertCount, upIndices, upIndexFormat);
    if (!primCount || !m_vs || !m_ps)
        return D3D_OK;
    if (g_vk.dbgSkipAfterWorld && m_rt[0] && m_rt[0]->m_format != D3DFMT_R32F)
    {
        // debug: once the lit world has started this frame, draw only 44-byte-vertex geometry into colour targets
        static uint64_t worldFrame = 0;
        if (m_streams[0].stride == 44 && m_streams[1].vb)
            worldFrame = m_frame;
        if (worldFrame == m_frame && m_streams[0].stride != 44 &&
            !(m_streams[0].stride == 32 && m_streams[0].vb &&
              static_cast<VertexBuffer *>(m_streams[0].vb)->m_b.m_size != 1048576))
            return D3D_OK;
    }
    Shader &vs = static_cast<VertexShader *>(m_vs)->m_s;
    Shader &ps = static_cast<PixelShader *>(m_ps)->m_s;
    if (!vs.m_info.ok || !ps.m_info.ok)
    {
        ++m_dropInfo;
        return D3D_OK;
    }
    ++m_draws;
    const bool points = type == D3DPT_POINTLIST;

    // the pixel shader's variant: which varyings arrive (filled below, only when the pipeline is looked up), depth /
    // shadow samplers, alpha test
    PixelVariant pv;
    for (uint32_t m = ps.m_info.samplersUsed; m; m &= m - 1)
    {
        const int k = __builtin_ctz(m);
        D3DFORMAT fmt;
        Image *img = ImageOf(m_tex[k], &fmt);
        if (img && img->depth && ps.m_info.samplerType[k] == 2)
        {
            pv.depthSamplers |= 1u << k;
            if (IsShadowFormat(fmt))
                pv.compareSamplers |= 1u << k;
        }
    }
    pv.alphaTest = m_rs[D3DRS_ALPHATESTENABLE] != 0 && m_rs[D3DRS_ALPHAFUNC] != D3DCMP_ALWAYS;
    // (VR arms: faded toward their cut edge, its share of pixels dropped by their vertices' alpha)
    const bool fade = m_armFade && !upVerts && m_decl;
    if (m_armFade)
    {
        static int s_fn;
        if (s_fn++ % 3000 == 0)
            Log("arm fade draw: %s (vertex declaration %s)", fade ? "faded" : "not", m_decl ? "set" : "none");
    }

    // the targets (their formats are part of the pipeline)
    const bool srgb = m_rs[D3DRS_SRGBWRITEENABLE] != 0;
    VkFormat colorFmt[4] = {};
    uint32_t ncolor = 0, samples = 1;
    bool x8[4] = {};
    for (int i = 0; i < 4; ++i)
        if (m_rt[i] && m_rt[i]->m_img)
        {
            colorFmt[i] = m_rt[i]->m_img->AttachFormat(srgb);
            ncolor = (uint32_t)i + 1;
            samples = m_rt[i]->m_img->samples;
            x8[i] = m_rt[i]->m_format == D3DFMT_X8R8G8B8 || m_rt[i]->m_format == D3DFMT_X8B8G8R8;
        }
    VkFormat depthFmt = VK_FORMAT_UNDEFINED;
    bool depthStencil = false;
    if (m_depth && m_depth->m_img && (!ncolor || m_depth->m_img->samples == samples))
    {
        depthFmt = m_depth->m_img->format;
        depthStencil = m_depth->m_img->stencil;
        if (!ncolor)
            samples = m_depth->m_img->samples;
    }
    if (!ncolor && depthFmt == VK_FORMAT_UNDEFINED)
    {
        ++m_dropTarget;
        return D3D_OK;
    }

    // blend state
    const bool blend = m_rs[D3DRS_ALPHABLENDENABLE] != 0;
    DWORD srcB = m_rs[D3DRS_SRCBLEND], dstB = m_rs[D3DRS_DESTBLEND];
    if (srcB == D3DBLEND_BOTHSRCALPHA)
        srcB = D3DBLEND_SRCALPHA, dstB = D3DBLEND_INVSRCALPHA;
    else if (srcB == D3DBLEND_BOTHINVSRCALPHA)
        srcB = D3DBLEND_INVSRCALPHA, dstB = D3DBLEND_SRCALPHA;
    const bool sepAlpha = m_rs[D3DRS_SEPARATEALPHABLENDENABLE] != 0;
    const DWORD srcA = sepAlpha ? m_rs[D3DRS_SRCBLENDALPHA] : srcB, dstA = sepAlpha ? m_rs[D3DRS_DESTBLENDALPHA] : dstB;
    const DWORD opC = m_rs[D3DRS_BLENDOP], opA = sepAlpha ? m_rs[D3DRS_BLENDOPALPHA] : opC;
    DWORD wm[4];
    for (int a = 0; a < 4; ++a)
        wm[a] = m_rs[a == 0 ? D3DRS_COLORWRITEENABLE : D3DRS_COLORWRITEENABLE1 + a - 1] & 0xF;
    const bool atoc = samples > 1 && m_rs[D3DRS_ADAPTIVETESS_Y] == MAKEFOURCC('A', 'T', 'O', 'C');
    const bool wire = m_rs[D3DRS_FILLMODE] == D3DFILL_WIREFRAME;
    const int topoClass = points ? 0 : (type == D3DPT_LINELIST || type == D3DPT_LINESTRIP) ? 1 : 2;

    const bool red = g_vk.dbgWorldRed && m_streams[0].stride == (g_vk.dbgWorldSimpleVs ? 44u : 32u) && m_rt[0] &&
                     m_streams[0].vb && static_cast<VertexBuffer *>(m_streams[0].vb)->m_b.m_size != 1048576 &&
                     m_rt[0]->m_format != D3DFMT_R32F && !upVerts;

    // Most draws use the same shaders, layout and state as the one before: the raw inputs of the pipeline choice are
    // compared with the last draw's, and when nothing changed its layout and pipeline are reused. The full lookup (the
    // vertex layout, both shader variants with a copy of the varyings, two locks, the hashes and the pipeline map) cost
    // about 2.7 microseconds a draw: 14 ms a frame at the 5,000+ draws of Kino's lobby, the render thread's whole
    // budget while the GPU waited.
    FastKey fk;
    memset(&fk, 0, sizeof(fk));
    fk.vs = &vs;
    fk.ps = &ps;
    fk.vsHash = vs.m_hash;
    fk.psHash = ps.m_hash;
    fk.decl = m_decl;
    fk.declHash = m_decl ? static_cast<const VertexDecl *>(m_decl)->m_hash : 0;
    fk.up = upVerts != nullptr;
    fk.upStride = upVerts ? upStride : 0;
    if (!upVerts)
        for (int st = 0; st < 16; ++st)
            fk.strides[st] = m_streams[st].stride;
    fk.topo = (uint32_t)topoClass | (uint32_t)points << 4 | (uint32_t)pv.alphaTest << 5 | (uint32_t)blend << 6 |
              (uint32_t)atoc << 7 | (uint32_t)wire << 8 | (uint32_t)depthStencil << 9 | (uint32_t)red << 10 |
              (uint32_t)fade << 11;
    fk.depthSamplers = pv.depthSamplers;
    fk.compareSamplers = pv.compareSamplers;
    for (int i = 0; i < 4; ++i)
    {
        fk.colorFmt[i] = colorFmt[i];
        fk.x8 |= (uint32_t)x8[i] << i;
    }
    fk.depthFmt = depthFmt;
    fk.samples = samples;
    fk.blendState[0] = blend ? srcB : 0;
    fk.blendState[1] = blend ? dstB : 0;
    fk.blendState[2] = blend ? srcA : 0;
    fk.blendState[3] = blend ? dstA : 0;
    fk.blendState[4] = blend ? opC : 0;
    fk.blendState[5] = blend ? opA : 0;
    fk.writeMask = wm[0] | wm[1] << 4 | wm[2] << 8 | wm[3] << 12;
    Layout *le = nullptr;
    Pipeline *pipePtr = nullptr;
    if (m_fastValid && memcmp(&fk, &m_fastKey, sizeof(fk)) == 0)
    {
        le = m_fastLe;
        pipePtr = m_fastPipe;
        ++m_fastHits;
    }
    else
    {
    le = GetLayout(vs, upVerts != nullptr, upStride, fade);
    std::shared_ptr<ShaderModule> vm = VsModule(vs, le->variant, points);
    pv.provided = vs.m_info.varyings;
    pv.fadeDither = le->variant.fadeColor;
    std::shared_ptr<ShaderModule> pm = PsModule(ps, pv);
    uint64_t pk = Mix(Mix((uint64_t)(uintptr_t)vm.get(), (uint64_t)(uintptr_t)pm.get()), le->hash);
    for (int i = 0; i < 4; ++i)
        pk = Mix(pk, (uint64_t)colorFmt[i] << 8 | (uint64_t)x8[i]);
    pk = Mix(pk, (uint64_t)depthFmt | (uint64_t)samples << 32 | (uint64_t)topoClass << 40 | (uint64_t)blend << 44 |
                     (uint64_t)atoc << 45 | (uint64_t)wire << 46 | (uint64_t)depthStencil << 47);
    if (blend)
        pk = Mix(pk, (uint64_t)srcB | (uint64_t)dstB << 5 | (uint64_t)srcA << 10 | (uint64_t)dstA << 15 | (uint64_t)opC << 20 |
                         (uint64_t)opA << 24);
    pk = Mix(pk, wm[0] | wm[1] << 4 | wm[2] << 8 | wm[3] << 12);
    if (red)
        pk = Mix(pk, 0xBADC0DEull);

    auto &pslot = m_pipes[pk];
    if (!pslot)
    {
        pslot = std::make_shared<Pipeline>();
        // everything the build needs, by value (the shaders may be released before a worker gets to it)
        auto pipe = pslot;
        auto vsCode = vs.m_code;
        auto psCode = ps.m_code;
        const uint64_t vsHash = vs.m_hash, psHash = ps.m_hash;
        const VertexVariant vv = le->variant;
        auto bindings = le->bindings;
        auto attrs = le->attrs;
        const bool x8a[4] = { x8[0], x8[1], x8[2], x8[3] };
        auto job = [=]() {
            {
                std::lock_guard<std::mutex> l(vm->mx);
                BuildModule(*vm, vsCode, vsHash, false, &vv, nullptr, points);
            }
            {
                std::lock_guard<std::mutex> l(pm->mx);
                BuildModule(*pm, psCode, psHash, true, nullptr, &pv, false);
            }
            if (vm->state != 1 || pm->state != 1)
            {
                pipe->state = -1;
                return;
            }
            VkPipelineShaderStageCreateInfo stages[2] = { { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO },
                                                          { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO } };
            stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
            stages[0].module = vm->module;
            if (red && g_vk.dbgWorldSimpleVs)
            {
                // debug: only the position transform, from the position input at location 0
                static VkShaderModule simpleVs = CompileModule(
                    "#version 450\nlayout(location = 0) in vec4 p;\n"
                    "layout(std140, set = 0, binding = 0) uniform VSConstF { vec4 cf[256]; };\n"
                    "void main() { vec4 q = vec4(p.xyz, 1.0); vec4 w = vec4(dot(q, cf[4]), dot(q, cf[5]), dot(q, cf[6]), "
                    "dot(q, cf[7])); gl_Position = vec4(dot(w, cf[0]), dot(w, cf[1]), dot(w, cf[2]), dot(w, cf[3])); }\n",
                    false, "simplevs", nullptr);
                stages[0].module = simpleVs;
            }
            stages[0].pName = "main";
            stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
            stages[1].module = pm->module;
            if (red)
            {
                // debug: these draws in solid red
                static VkShaderModule redModule = CompileModule(
                    "#version 450\nlayout(location = 0) out vec4 c0;\nvoid main() { c0 = vec4(1.0, 0.0, 0.0, 1.0); }\n", true,
                    "red", nullptr);
                stages[1].module = redModule;
            }
            stages[1].pName = "main";
            VkPipelineVertexInputStateCreateInfo vin = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
            vin.vertexBindingDescriptionCount = (uint32_t)bindings.size();
            vin.pVertexBindingDescriptions = bindings.data();
            vin.vertexAttributeDescriptionCount = (uint32_t)attrs.size();
            vin.pVertexAttributeDescriptions = attrs.data();
            VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
            ia.topology = topoClass == 0 ? VK_PRIMITIVE_TOPOLOGY_POINT_LIST : topoClass == 1 ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST
                                                                                              : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            VkPipelineViewportStateCreateInfo vps = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
            vps.viewportCount = 1;
            vps.scissorCount = 1;
            VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
            rs.polygonMode = wire ? VK_POLYGON_MODE_LINE : VK_POLYGON_MODE_FILL;
            rs.lineWidth = 1.0f;
            VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
            ms.rasterizationSamples = (VkSampleCountFlagBits)samples;
            ms.alphaToCoverageEnable = atoc;
            VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
            VkPipelineColorBlendAttachmentState cba[4] = {};
            for (uint32_t i = 0; i < ncolor; ++i)
            {
                cba[i].blendEnable = blend;
                cba[i].srcColorBlendFactor = BlendFactor(srcB, x8a[0]);
                cba[i].dstColorBlendFactor = BlendFactor(dstB, x8a[0]);
                cba[i].colorBlendOp = BlendOp(opC);
                cba[i].srcAlphaBlendFactor = BlendFactor(srcA, x8a[0]);
                cba[i].dstAlphaBlendFactor = BlendFactor(dstA, x8a[0]);
                cba[i].alphaBlendOp = BlendOp(opA);
                cba[i].colorWriteMask = wm[i];
            }
            VkPipelineColorBlendStateCreateInfo cb = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
            cb.attachmentCount = ncolor;
            cb.pAttachments = cba;
            const VkDynamicState dyn[] = {
                VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_BIAS, VK_DYNAMIC_STATE_BLEND_CONSTANTS,
                VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE,
                VK_DYNAMIC_STATE_CULL_MODE, VK_DYNAMIC_STATE_FRONT_FACE, VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY,
                VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP,
                VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE, VK_DYNAMIC_STATE_STENCIL_OP,
                VK_DYNAMIC_STATE_DEPTH_BIAS_ENABLE, VK_DYNAMIC_STATE_PRIMITIVE_RESTART_ENABLE,
            };
            VkPipelineDynamicStateCreateInfo dy = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
            dy.dynamicStateCount = (uint32_t)(sizeof(dyn) / sizeof(dyn[0]));
            dy.pDynamicStates = dyn;
            VkPipelineRenderingCreateInfo ri = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
            ri.colorAttachmentCount = ncolor;
            ri.pColorAttachmentFormats = colorFmt;
            ri.depthAttachmentFormat = depthFmt;
            ri.stencilAttachmentFormat = depthStencil ? depthFmt : VK_FORMAT_UNDEFINED;
            // foveated rendering: the rate image's rate replaces the pipeline's (1x1) where a pass has one
            VkPipelineFragmentShadingRateStateCreateInfoKHR fsr = { VK_STRUCTURE_TYPE_PIPELINE_FRAGMENT_SHADING_RATE_STATE_CREATE_INFO_KHR };
            fsr.fragmentSize = { 1, 1 };
            fsr.combinerOps[0] = VK_FRAGMENT_SHADING_RATE_COMBINER_OP_KEEP_KHR;
            fsr.combinerOps[1] = VK_FRAGMENT_SHADING_RATE_COMBINER_OP_REPLACE_KHR;
            if (g_vk.fsr)
                ri.pNext = &fsr;
            VkGraphicsPipelineCreateInfo gi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
            gi.pNext = &ri;
            if (g_vk.fsr)
                gi.flags |= VK_PIPELINE_CREATE_RENDERING_FRAGMENT_SHADING_RATE_ATTACHMENT_BIT_KHR;
            gi.stageCount = 2;
            gi.pStages = stages;
            gi.pVertexInputState = &vin;
            gi.pInputAssemblyState = &ia;
            gi.pViewportState = &vps;
            gi.pRasterizationState = &rs;
            gi.pMultisampleState = &ms;
            gi.pDepthStencilState = &ds;
            gi.pColorBlendState = &cb;
            gi.pDynamicState = &dy;
            gi.layout = g_vk.pipelineLayout;
            VkPipeline p = VK_NULL_HANDLE;
            if (vkCreateGraphicsPipelines(g_vk.dev, g_vk.pipelineCache, 1, &gi, nullptr, &p) != VK_SUCCESS)
            {
                Log("pipeline creation failed (vs %016llx, ps %016llx)", (unsigned long long)vsHash, (unsigned long long)psHash);
                pipe->state = -1;
                return;
            }
            pipe->pipe = p;
            pipe->state = 1;
            NotePipelineBuilt(vsHash, psHash);
        };
        // inside an occlusion query the draw can't wait for a later frame (the count would be 0): built now
        if (m_async && !m_query)
            Enqueue(job);
        else
        {
            ++m_jobsTotal;
            job();
            ++m_jobsDone;
        }
    }
    pipePtr = pslot.get();
    memcpy(&m_fastKey, &fk, sizeof(fk));
    m_fastLe = le;
    m_fastPipe = pipePtr;
    m_fastValid = true;
    }
    if (g_vk.dumpGlsl)
    {
        // debug: what each sampler of a new pixel shader reads (main\vk_validate containing glsl)
        static std::unordered_map<uint64_t, int> seenPs;
        if (seenPs.size() < 150 && seenPs[ps.m_hash]++ == 0)
        {
            std::string t = "ps " + std::to_string(ps.m_hash) + " samplers:";
            for (uint32_t m = ps.m_info.samplersUsed; m; m &= m - 1)
            {
                const int k = __builtin_ctz(m);
                D3DFORMAT f;
                Image *img = ImageOf(m_tex[k], &f);
                char b[200];
                if (!img)
                    snprintf(b, sizeof(b), " s%d(type %d: none)", k, ps.m_info.samplerType[k]);
                else
                    snprintf(b, sizeof(b), " s%d(type %d: fmt %08x %ux%u view %d lv %u up %u rt %u%s)", k,
                             ps.m_info.samplerType[k], (unsigned)f, img->w, img->h, (int)img->viewType, img->levels,
                             img->uploads, img->renders, img->depth ? " depth" : "");
                t += b;
            }
            Log("%s", t.c_str());
        }
    }
    Pipeline &pipe = *pipePtr;
    {
        const uint64_t n = ProfTicks();
        m_prof[1] += n - pt;
        pt = n;
    }
    if (m_query && pipe.state.load() == 0)
    {
        // an occlusion query's draw whose pipeline a worker is still building: wait for it (a short wait, once)
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (pipe.state.load() == 0 && std::chrono::steady_clock::now() < until)
            std::this_thread::yield();
    }
    if (pipe.state.load() != 1)
    {
        ++m_drawsSkipped; // compiling (or failed): this draw waits for a later frame
        ++(pipe.state.load() < 0 ? m_dropFailed : m_dropCompiling);
        return D3D_OK;
    }

    {
        // a full-screen filter that starts a scope and covers the whole colour target with opaque pixels: the scope
        // needn't load what was there (Device::FullScreenNext)
        static const bool loadAll = [] {
            const char *e = getenv("BO1_VK_LOADALL");
            return e && *e && *e != '0';
        }();
        const bool hint = m_fullScreenNext;
        m_fullScreenNext = false;
        const bool starts = !m_inPass || m_passDirty || (m_rs[D3DRS_SRGBWRITEENABLE] != 0) != m_passSrgb;
        m_passOverwrites = false;
        if (hint && starts && !loadAll && m_rt[0] && !m_rt[1] && !m_rt[2] && !m_rt[3] && m_rt[0]->m_img && !ps.m_info.kills
            && !m_rs[D3DRS_ALPHABLENDENABLE] && !m_rs[D3DRS_ALPHATESTENABLE] && !m_rs[D3DRS_SCISSORTESTENABLE]
            && (m_rs[D3DRS_COLORWRITEENABLE] & 0xF) == 0xF && !m_rs[D3DRS_STENCILENABLE] && m_vp.X == 0 && m_vp.Y == 0
            && m_vp.Width >= m_rt[0]->m_w && m_vp.Height >= m_rt[0]->m_h)
            m_passOverwrites = true;
    }
    const bool began = BeginPass();
    m_passOverwrites = false;
    if (!began)
    {
        ++m_dropPass;
        return D3D_OK;
    }
    if (g_vk.dumpGlsl && m_frame > 900 && m_frame < 903 && !upVerts && m_streams[0].stride == 44 && m_rt[0] && m_rt[0]->m_format != D3DFMT_R32F)
    {
        // debug: a world draw's state (two frames' worth, once the map is running)
        static int n = 0;
        if (n++ < 16)
            Log("world draw f%llu: %s prims %u start %u base %d | rt0 %08x %ux%u ds %08x %ux%u samples %u | vp %u %u %u %u z "
                "%.2f-%.2f | zen %u zfn %u zw %u | sten %u fn %u ref %u mask %x | cull %u | cw %x | blend %u %u %u | "
                "scissor %u | fill %u | atest %u | bias %08x %08x | srgbw %u",
                (unsigned long long)m_frame, indexed ? "indexed" : "plain", primCount, startIndex, baseVertex,
                m_rt[0] ? (unsigned)m_rt[0]->m_format : 0u, m_rt[0] ? m_rt[0]->m_w : 0u, m_rt[0] ? m_rt[0]->m_h : 0u,
                m_depth ? (unsigned)m_depth->m_format : 0u, m_depth ? m_depth->m_w : 0u, m_depth ? m_depth->m_h : 0u, samples,
                (unsigned)m_vp.X, (unsigned)m_vp.Y, (unsigned)m_vp.Width, (unsigned)m_vp.Height, m_vp.MinZ, m_vp.MaxZ,
                (unsigned)m_rs[D3DRS_ZENABLE], (unsigned)m_rs[D3DRS_ZFUNC], (unsigned)m_rs[D3DRS_ZWRITEENABLE],
                (unsigned)m_rs[D3DRS_STENCILENABLE], (unsigned)m_rs[D3DRS_STENCILFUNC], (unsigned)m_rs[D3DRS_STENCILREF],
                (unsigned)m_rs[D3DRS_STENCILMASK], (unsigned)m_rs[D3DRS_CULLMODE], (unsigned)m_rs[D3DRS_COLORWRITEENABLE],
                (unsigned)m_rs[D3DRS_ALPHABLENDENABLE], (unsigned)srcB, (unsigned)dstB, (unsigned)m_rs[D3DRS_SCISSORTESTENABLE],
                (unsigned)m_rs[D3DRS_FILLMODE], (unsigned)m_rs[D3DRS_ALPHATESTENABLE], (unsigned)m_rs[D3DRS_DEPTHBIAS],
                (unsigned)m_rs[D3DRS_SLOPESCALEDEPTHBIAS], (unsigned)m_rs[D3DRS_SRGBWRITEENABLE]);
    }
    VkCommandBuffer cb = m_cur->main;
    if (m_boundPipe != pipe.pipe)
    {
        FlushDraw();
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe.pipe);
        m_boundPipe = pipe.pipe;
    }
    {
        const uint64_t n = ProfTicks();
        m_prof[5] += n - pt; // the pass and the pipeline bind
        pt = n;
    }
    SetDynamicState(type);
    {
        const uint64_t n = ProfTicks();
        m_prof[2] += n - pt;
        pt = n;
    }
    if (pv.depthSamplers || pv.compareSamplers)
        m_dirtyTex |= ps.m_info.samplersUsed; // compare / plain samplers can change with the bound texture
    for (uint32_t m = ps.m_info.samplersUsed; m; m &= m - 1)
    {
        const int k = __builtin_ctz(m);
        if (m_pushedWant[k] != (ps.m_info.samplerType[k] ? ps.m_info.samplerType[k] : 2))
            m_dirtyTex |= 1u << k; // this shader reads the slot as another type (2D / cube / volume)
    }
    for (uint32_t m = vs.m_info.samplersUsed & 0xF; m; m &= m - 1)
    {
        const int k = __builtin_ctz(m);
        if (m_pushedWant[16 + k] != (vs.m_info.samplerType[k] ? vs.m_info.samplerType[k] : 2))
            m_dirtyTex |= 1u << (16 + k);
    }
    if (g_vk.dbgPushAlways)
    {
        m_dirtyVsF = m_dirtyPsF = m_dirtyVsIB = m_dirtyPsIB = m_dirtyDriver = true;
        m_dirtyTex = 0xFFFFFu;
    }
    PushConstantsAndTextures(vs.m_info, ps.m_info, false);
    {
        const uint64_t n = ProfTicks();
        m_prof[3] += n - pt;
        pt = n;
    }

    // vertices
    const uint64_t now = g_recording.load();
    if (upVerts)
    {
        LinearSlice sl;
        const size_t bytes = (size_t)upVertCount * upStride;
        if (!LinearAlloc(bytes, 16, sl))
            return D3D_OK;
        memcpy(sl.ptr, upVerts, bytes);
        BindVb(cb, 0, sl.buf, sl.offset);
    }
    else
        for (uint32_t m = le->streamsUsed; m; m &= m - 1)
        {
            const uint32_t st = (uint32_t)__builtin_ctz(m);
            VertexBuffer *vb = static_cast<VertexBuffer *>(m_streams[st].vb);
            if (!vb)
            {
                ++m_dropStream;
                return D3D_OK;
            }
            vb->m_b.m_lastUse = now;
            const VkDeviceSize off = m_streams[st].offset;
            if (g_vk.dbgCopyVb && st == 0 && vb->m_b.m_size > (16u << 20))
            {
                // debug: bind a copy of the stream's tail (vertices past 16 MB) at a small offset
                const size_t bytes = std::min<size_t>(vb->m_b.m_size - off, 256u << 10);
                LinearSlice sl;
                if (LinearAlloc(bytes, 16, sl))
                {
                    memcpy(sl.ptr, vb->m_b.m_cur.ptr + off, bytes);
                    BindVb(cb, st, sl.buf, sl.offset);
                    continue;
                }
            }
            BindVb(cb, st, vb->m_b.m_cur.buf, off);
        }
    const UINT count = VertexCount(type, primCount);
    if (g_vk.dumpGlsl && m_frame == 1200)
    {
        char b[300];
        snprintf(b, sizeof(b), "draw rt %04x(%08x %ux%u s%u) ds %04x | zen %u fn %u zw %u | stride %u streams %x | blend %u cw %x | vs %05llu",
                 m_rt[0] && m_rt[0]->m_img ? (unsigned)((uintptr_t)m_rt[0]->m_img.get() >> 4 & 0xFFFF) : 0u,
                 m_rt[0] ? (unsigned)m_rt[0]->m_format : 0u, m_rt[0] ? m_rt[0]->m_w : 0u, m_rt[0] ? m_rt[0]->m_h : 0u,
                 m_rt[0] && m_rt[0]->m_img ? m_rt[0]->m_img->samples : 0u,
                 m_depth && m_depth->m_img ? (unsigned)((uintptr_t)m_depth->m_img.get() >> 4 & 0xFFFF) : 0u,
                 (unsigned)m_rs[D3DRS_ZENABLE], (unsigned)m_rs[D3DRS_ZFUNC], (unsigned)m_rs[D3DRS_ZWRITEENABLE],
                 upVerts ? upStride : m_streams[0].stride, le->streamsUsed, (unsigned)m_rs[D3DRS_ALPHABLENDENABLE],
                 (unsigned)m_rs[D3DRS_COLORWRITEENABLE], (unsigned long long)(vs.m_hash % 100000));
        DbgSeq(b);
    }
    if (g_vk.dumpGlsl && g_recording.load() <= 8)
    {
        // debug: every draw of the first submissions
        static int n = 0;
        if (n++ < 600)
        {
            std::string t;
            for (uint32_t m = le->streamsUsed; m; m &= m - 1)
            {
                const uint32_t st = (uint32_t)__builtin_ctz(m);
                const VertexBuffer *vbs = static_cast<const VertexBuffer *>(m_streams[st].vb);
                char b[120];
                snprintf(b, sizeof(b), " s%u(off %u stride %u size %u)", st, m_streams[st].offset, m_streams[st].stride,
                         vbs ? vbs->m_b.m_size : 0u);
                t += b;
            }
            Log("sub %llu draw: type %d prims %u count %u %s%s start %u base %d upstride %u ib %u attrs %zu%s rt %08x %ux%u",
                (unsigned long long)g_recording.load(), (int)type, primCount, count, upVerts ? "UP" : "VB",
                indexed ? " indexed" : "", indexed ? startIndex : startVertex, baseVertex, upStride,
                (!upIndices && indexed && m_ib) ? static_cast<IndexBuffer *>(m_ib)->m_b.m_size : 0u, le->attrs.size(),
                upVerts ? "" : t.c_str(), m_rt[0] ? (unsigned)m_rt[0]->m_format : 0u, m_rt[0] ? m_rt[0]->m_w : 0u,
                m_rt[0] ? m_rt[0]->m_h : 0u);
        }
    }
    if (g_vk.dumpGlsl)
    {
        // debug: attributes that read past a vertex's stride (UP data), and non-indexed draws past a stream's end
        static int bad = 0;
        if (bad < 16)
        {
            for (const auto &a : le->attrs)
            {
                const uint32_t stride = upVerts ? upStride : m_streams[a.binding].stride;
                const VkFormat f = a.format;
                const uint32_t sz = (f == VK_FORMAT_R32G32B32A32_SFLOAT) ? 16 : (f == VK_FORMAT_R32G32B32_SFLOAT) ? 12
                                    : (f == VK_FORMAT_R32G32_SFLOAT || f == VK_FORMAT_R16G16B16A16_SINT ||
                                       f == VK_FORMAT_R16G16B16A16_SNORM || f == VK_FORMAT_R16G16B16A16_UNORM ||
                                       f == VK_FORMAT_R16G16B16A16_SFLOAT) ? 8 : 4;
                if (a.offset + sz > stride)
                {
                    ++bad;
                    Log("attribute past the vertex: %s stream %u stride %u attr offset %u size %u (location %u) count %u",
                        upVerts ? "UP" : "VB", a.binding, stride, a.offset, sz, a.location, count);
                }
            }
            if (!upVerts && !indexed)
                for (uint32_t m = le->streamsUsed; m; m &= m - 1)
                {
                    const uint32_t st = (uint32_t)__builtin_ctz(m);
                    const VertexBuffer *vbs = static_cast<const VertexBuffer *>(m_streams[st].vb);
                    const int64_t end = (int64_t)m_streams[st].offset + ((int64_t)startVertex + count) * m_streams[st].stride;
                    if (vbs && end > (int64_t)vbs->m_b.m_size)
                    {
                        ++bad;
                        Log("OOB plain draw: stream %u stride %u off %u start %u count %u needs %lld size %u", st,
                            m_streams[st].stride, m_streams[st].offset, startVertex, count, (long long)end, vbs->m_b.m_size);
                    }
                }
        }
    }
    if (indexed)
    {
        if (upIndices)
        {
            const size_t isz = upIndexFormat == D3DFMT_INDEX32 ? 4 : 2;
            LinearSlice sl;
            if (!LinearAlloc(count * isz, 16, sl))
                return D3D_OK;
            memcpy(sl.ptr, upIndices, count * isz);
            BindIb(cb, sl.buf, sl.offset, isz == 4 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
            FlushDraw();
            vkCmdDrawIndexed(cb, count, 1, 0, 0, 0);
        }
        else
        {
            IndexBuffer *ib = static_cast<IndexBuffer *>(m_ib);
            if (!ib)
            {
                ++m_dropStream;
                return D3D_OK;
            }
            ib->m_b.m_lastUse = now;
            if (g_vk.dumpGlsl)
            {
                // debug: does this draw read past the end of a stream or of the index buffer?
                static int bad = 0, checked = 0;
                const size_t isz = ib->m_format == D3DFMT_INDEX32 ? 4 : 2;
                if (m_frame > 900 && m_streams[0].stride == 44 && checked++ < 200000 && bad < 12)
                {
                    if ((size_t)(startIndex + count) * isz > ib->m_b.m_size)
                    {
                        ++bad;
                        Log("OOB indices: start %u count %u size %u", startIndex, count, ib->m_b.m_size);
                    }
                    else
                    {
                        uint32_t mx = 0, mn = UINT32_MAX;
                        for (UINT q = 0; q < count; ++q)
                        {
                            const uint32_t v = isz == 4 ? ((const uint32_t *)ib->m_b.m_cur.ptr)[startIndex + q]
                                                        : ((const uint16_t *)ib->m_b.m_cur.ptr)[startIndex + q];
                            mx = std::max(mx, v);
                            mn = std::min(mn, v);
                        }
                        for (uint32_t m = le->streamsUsed; m; m &= m - 1)
                        {
                            const uint32_t st = (uint32_t)__builtin_ctz(m);
                            const VertexBuffer *vbs = static_cast<const VertexBuffer *>(m_streams[st].vb);
                            const int64_t end = (int64_t)m_streams[st].offset + ((int64_t)mx + baseVertex + 1) * m_streams[st].stride;
                            if (vbs && end > (int64_t)vbs->m_b.m_size)
                            {
                                ++bad;
                                Log("OOB vertices: stream %u stride %u off %u base %d idx %u-%u needs %lld size %u (prims %u start %u)",
                                    st, m_streams[st].stride, m_streams[st].offset, baseVertex, mn, mx, (long long)end,
                                    vbs->m_b.m_size, primCount, startIndex);
                            }
                        }
                    }
                }
            }
            static int dumped = 0;
            if (g_vk.dumpGlsl && dumped < 8 && m_frame > 900 && m_streams[0].stride == 44 && m_streams[0].vb && m_rt[0] && m_rt[0]->m_format != D3DFMT_R32F && m_streams[1].vb)
            {
                // a world vertex as the GPU will read it, and the pixel constants in force
                ++dumped;
                VertexBuffer *vb0 = static_cast<VertexBuffer *>(m_streams[0].vb);
                const uint32_t idx = ib->m_format == D3DFMT_INDEX32 ? ((const uint32_t *)ib->m_b.m_cur.ptr)[startIndex]
                                                                     : ((const uint16_t *)ib->m_b.m_cur.ptr)[startIndex];
                const size_t at = m_streams[0].offset + (size_t)((int64_t)idx + baseVertex) * 44;
                std::string t;
                char hx[8];
                for (int k = 0; k < 44 && at + k < vb0->m_b.m_size; ++k)
                {
                    snprintf(hx, sizeof(hx), "%02x%s", vb0->m_b.m_cur.ptr[at + k], (k % 4 == 3) ? " " : "");
                    t += hx;
                }
                Log("world vertex idx %u base %d at %zu of %u: %s | s1 off %u stride %u | prims %u start %u", idx, baseVertex, at,
                    vb0->m_b.m_size, t.c_str(), m_streams[1].offset, m_streams[1].stride, primCount, startIndex);
                std::string vc;
                for (int r = 0; r < 8; ++r)
                {
                    char b[120];
                    snprintf(b, sizeof(b), " c%d(%g %g %g %g)", r, m_vsF[r][0], m_vsF[r][1], m_vsF[r][2], m_vsF[r][3]);
                    vc += b;
                }
                // the vertex through those constants, as the world shader computes it
                float p[4];
                memcpy(p, vb0->m_b.m_cur.ptr + at, 12);
                p[3] = 1.0f;
                float wp[4], cp[4];
                for (int r = 0; r < 4; ++r)
                    wp[r] = p[0] * m_vsF[4 + r][0] + p[1] * m_vsF[4 + r][1] + p[2] * m_vsF[4 + r][2] + p[3] * m_vsF[4 + r][3];
                for (int r = 0; r < 4; ++r)
                    cp[r] = wp[0] * m_vsF[r][0] + wp[1] * m_vsF[r][1] + wp[2] * m_vsF[r][2] + wp[3] * m_vsF[r][3];
                Log("vs consts%s | clip %g %g %g %g  ndc %g %g %g | shader %llu frame %llu rt %08x | scissor %d: %ld %ld %ld %ld "
                    "pass %ux%u",
                    vc.c_str(), cp[0], cp[1], cp[2], cp[3], cp[0] / cp[3], cp[1] / cp[3], cp[2] / cp[3],
                    (unsigned long long)vs.m_hash, (unsigned long long)m_frame, m_rt[0] ? (unsigned)m_rt[0]->m_format : 0u,
                    (int)m_rs[D3DRS_SCISSORTESTENABLE], (long)m_scissor.left, (long)m_scissor.top, (long)m_scissor.right,
                    (long)m_scissor.bottom, m_passExtent.width, m_passExtent.height);
            }
            if (g_vk.dbgCopyIb)
            {
                // debug: draw from a copy of this draw's indices
                const size_t isz = ib->m_format == D3DFMT_INDEX32 ? 4 : 2;
                LinearSlice sl;
                if (LinearAlloc(count * isz, 16, sl))
                {
                    memcpy(sl.ptr, ib->m_b.m_cur.ptr + (size_t)startIndex * isz, count * isz);
                    BindIb(cb, sl.buf, sl.offset, isz == 4 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
                    FlushDraw();
                    vkCmdDrawIndexed(cb, count, 1, 0, baseVertex, 0);
                }
            }
            else
            {
                const VkIndexType it = ib->m_format == D3DFMT_INDEX32 ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16;
                BindIb(cb, ib->m_b.m_cur.buf, 0, it);
                if (m_pend.on && g_vk.mergeDraws && m_pend.ib == ib->m_b.m_cur.buf && m_pend.type == it &&
                    m_pend.base == baseVertex && m_pend.first + m_pend.count == startIndex)
                {
                    m_pend.count += count; // carries straight on: one draw
                    ++m_mergedDraws;
                }
                else
                {
                    FlushDraw();
                    m_pend.on = true;
                    m_pend.ib = ib->m_b.m_cur.buf;
                    m_pend.type = it;
                    m_pend.first = startIndex;
                    m_pend.count = count;
                    m_pend.base = baseVertex;
                }
            }
        }
    }
    else
    {
        FlushDraw();
        vkCmdDraw(cb, count, 1, upVerts ? 0 : startVertex, 0);
    }
    m_prof[4] += ProfTicks() - pt;
    ++m_profDraws;
    if (g_vkDrawProf)
    {
        const void *key = m_rt[0] ? (const void *)m_rt[0]->m_img.get() : m_depth ? (const void *)m_depth->m_img.get() : nullptr;
        {
            const uint32_t tw = m_rt[0] ? m_rt[0]->m_w : m_depth ? m_depth->m_w : 0;
            const uint32_t th = m_rt[0] ? m_rt[0]->m_h : m_depth ? m_depth->m_h : 0;
            const uint32_t stride = upVerts ? upStride : m_streams[0].stride;
            const uint64_t kind = (uint64_t)(tw & 0xFFF) << 52 | (uint64_t)(th & 0xFFF) << 40 | (uint64_t)(stride & 0xFF) << 32 |
                                  (uint64_t)(le->streamsUsed & 0xFF) << 24 | (upVerts ? 1u << 16 : 0u) | (indexed ? 1u << 17 : 0u);
            KindDraws &k = m_profKinds[kind];
            ++k.draws;
            k.prims += primCount;
        }
        TargetDraws &t = m_profTargets[key];
        if (!t.draws++)
        {
            if (m_rt[0])
                t.w = m_rt[0]->m_w, t.h = m_rt[0]->m_h, t.fmt = (uint32_t)m_rt[0]->m_format;
            else if (m_depth)
                t.w = m_depth->m_w, t.h = m_depth->m_h, t.fmt = (uint32_t)m_depth->m_format, t.depthOnly = true;
        }
    }
    return D3D_OK;
}
} // namespace bo1vk

// ---------------------------------------------------------------------------------------------------------------------
// StretchRect into a multisampled surface (a single-sampled source: an upscaler's output into a multisampled back
// buffer). Vulkan copies and blits cannot write a multisampled image, so a full-screen triangle draws it: every sample
// of each pixel gets the source's colour.
namespace bo1vk
{
namespace
{
struct CopyPipes
{
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkShaderModule vs = VK_NULL_HANDLE, fs = VK_NULL_HANDLE;
    VkSampler linear = VK_NULL_HANDLE, nearest = VK_NULL_HANDLE;
    std::unordered_map<uint64_t, VkPipeline> pipes; // by format and sample count
    bool failed = false;
};
CopyPipes g_copy;

// a descriptor set for one draw of the copy / SGSR passes. These were push descriptors, but on Adreno a set pushed in
// the middle of a frame (after the game's draws had bound their own sets) was ignored: the passes sampled nothing and
// the upscaled scene came out black. Sets from a small pool, retired (like the texture pool) once the GPU is past them
VkDescriptorSet OneOffSet(VkDescriptorSetLayout layout, const VkWriteDescriptorSet *writes, uint32_t n)
{
    static VkDescriptorPool s_pool;
    static uint32_t s_used;
    constexpr uint32_t kSets = 256;
    if (!s_pool || s_used >= kSets)
    {
        if (s_pool)
        {
            const VkDescriptorPool old = s_pool;
            DeferDestroy([old] { vkDestroyDescriptorPool(g_vk.dev, old, nullptr); }, g_recording.load());
        }
        VkDescriptorPoolSize ps = { VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kSets * 4 };
        VkDescriptorPoolCreateInfo pi = { VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
        pi.maxSets = kSets;
        pi.poolSizeCount = 1;
        pi.pPoolSizes = &ps;
        s_pool = VK_NULL_HANDLE;
        s_used = 0;
        if (vkCreateDescriptorPool(g_vk.dev, &pi, nullptr, &s_pool) != VK_SUCCESS)
            return VK_NULL_HANDLE;
    }
    VkDescriptorSetAllocateInfo ai = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
    ai.descriptorPool = s_pool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &layout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (vkAllocateDescriptorSets(g_vk.dev, &ai, &set) != VK_SUCCESS)
        return VK_NULL_HANDLE;
    ++s_used;
    VkWriteDescriptorSet w[4];
    for (uint32_t i = 0; i < n && i < 4; ++i)
    {
        w[i] = writes[i];
        w[i].dstSet = set;
    }
    vkUpdateDescriptorSets(g_vk.dev, std::min(n, 4u), w, 0, nullptr);
    return set;
}

void BindOneOff(VkCommandBuffer cb, VkPipelineLayout pl, VkDescriptorSetLayout sl, const VkWriteDescriptorSet *w, uint32_t n)
{
    const VkDescriptorSet set = OneOffSet(sl, w, n);
    if (set)
        vkCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pl, 0, 1, &set, 0, nullptr);
}

bool CopySetup()
{
    if (g_copy.layout)
        return true;
    if (g_copy.failed)
        return false;
    static const char *kVs = R"(#version 450
layout(push_constant) uniform P { vec4 uv; } pc; // the source rectangle: u0 v0 u1 v1
layout(location = 0) out vec2 v_uv;
void main()
{
    vec2 t = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2); // 0,0  2,0  0,2: covers the viewport
    v_uv = mix(pc.uv.xy, pc.uv.zw, t);
    gl_Position = vec4(t * 2.0 - 1.0, 0.0, 1.0);
}
)";
    static const char *kFs = R"(#version 450
layout(set = 0, binding = 0) uniform sampler2D src;
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o;
void main() { o = texture(src, v_uv); }
)";
    std::string err;
    g_copy.vs = CompileModule(kVs, false, "bo1vk_copy.vert", &err);
    g_copy.fs = CompileModule(kFs, true, "bo1vk_copy.frag", &err);
    if (!g_copy.vs || !g_copy.fs)
    {
        Log("multisample copy shaders: %s", err.c_str());
        g_copy.failed = true;
        return false;
    }
    VkDescriptorSetLayoutBinding b = { 0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
    VkDescriptorSetLayoutCreateInfo sl = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    sl.bindingCount = 1;
    sl.pBindings = &b;
    VkPushConstantRange pr = { VK_SHADER_STAGE_VERTEX_BIT, 0, 16 };
    VkPipelineLayoutCreateInfo pl = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &g_copy.setLayout;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &pr;
    VkSamplerCreateInfo si = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.maxLod = 0.0f;
    if (vkCreateDescriptorSetLayout(g_vk.dev, &sl, nullptr, &g_copy.setLayout) != VK_SUCCESS ||
        vkCreatePipelineLayout(g_vk.dev, &pl, nullptr, &g_copy.layout) != VK_SUCCESS ||
        vkCreateSampler(g_vk.dev, &si, nullptr, &g_copy.nearest) != VK_SUCCESS)
    {
        g_copy.failed = true;
        return false;
    }
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    if (vkCreateSampler(g_vk.dev, &si, nullptr, &g_copy.linear) != VK_SUCCESS)
    {
        g_copy.failed = true;
        return false;
    }
    return true;
}

VkPipeline CopyPipe(VkFormat fmt, uint32_t samples)
{
    const uint64_t key = (uint64_t)fmt << 8 | samples;
    auto it = g_copy.pipes.find(key);
    if (it != g_copy.pipes.end())
        return it->second;
    VkPipelineShaderStageCreateInfo st[2] = {};
    st[0] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, g_copy.vs, "main" };
    st[1] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, g_copy.fs, "main" };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = (VkSampleCountFlagBits)samples;
    VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
    VkPipelineColorBlendAttachmentState cb = {};
    cb.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo bs = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    bs.attachmentCount = 1;
    bs.pAttachments = &cb;
    const VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dy = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    dy.dynamicStateCount = 2;
    dy.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo rci = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
    rci.colorAttachmentCount = 1;
    rci.pColorAttachmentFormats = &fmt;
    VkGraphicsPipelineCreateInfo gi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    gi.pNext = &rci;
    gi.stageCount = 2;
    gi.pStages = st;
    gi.pVertexInputState = &vi;
    gi.pInputAssemblyState = &ia;
    gi.pViewportState = &vp;
    gi.pRasterizationState = &rs;
    gi.pMultisampleState = &ms;
    gi.pDepthStencilState = &ds;
    gi.pColorBlendState = &bs;
    gi.pDynamicState = &dy;
    gi.layout = g_copy.layout;
    VkPipeline p = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(g_vk.dev, g_vk.pipelineCache, 1, &gi, nullptr, &p) != VK_SUCCESS)
        p = VK_NULL_HANDLE;
    g_copy.pipes[key] = p;
    return p;
}
} // namespace

bool Device::DrawCopy(Image &src, uint32_t srcLevel, const RECT &s, Image &dst, uint32_t dstLevel, uint32_t dstLayer,
                      const RECT &d, bool linear, bool srcSrgb)
{
    if (src.depth || dst.depth || src.samples != 1 || !CopySetup())
        return false;
    const VkFormat fmt = dst.AttachFormat(false);
    const VkPipeline pipe = CopyPipe(fmt, dst.samples);
    if (!pipe)
        return false;
    EndPass();
    VkCommandBuffer cb = MainCmd();
    VkRenderingAttachmentInfo ca = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
    ca.imageView = dst.AttachView(dstLevel, dstLayer, false);
    ca.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    ca.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    const uint32_t dw = std::max(1u, dst.w >> dstLevel), dh = std::max(1u, dst.h >> dstLevel);
    VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO };
    ri.renderArea = { { 0, 0 }, { dw, dh } };
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &ca;
    vkCmdBeginRendering(cb, &ri);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    VkViewport vp = { (float)d.left, (float)d.top, (float)(d.right - d.left), (float)(d.bottom - d.top), 0.0f, 1.0f };
    const LONG x0 = std::max(0L, (long)d.left), y0 = std::max(0L, (long)d.top);
    const LONG x1 = std::min((LONG)dw, d.right), y1 = std::min((LONG)dh, d.bottom);
    if (x1 <= x0 || y1 <= y0)
    {
        vkCmdEndRendering(cb);
        return true;
    }
    VkRect2D sc = { { (int32_t)x0, (int32_t)y0 }, { (uint32_t)(x1 - x0), (uint32_t)(y1 - y0) } };
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdSetScissor(cb, 0, 1, &sc);
    const float sw = (float)std::max(1u, src.w >> srcLevel), sh = (float)std::max(1u, src.h >> srcLevel);
    const float uv[4] = { s.left / sw, s.top / sh, s.right / sw, s.bottom / sh };
    vkCmdPushConstants(cb, g_copy.layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 16, uv);
    VkDescriptorImageInfo ii = { linear ? g_copy.linear : g_copy.nearest, src.SampleView(srcSrgb && src.HasSrgb()),
                                 VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet w = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
    w.dstBinding = 0;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &ii;
    BindOneOff(cb, g_copy.layout, g_copy.setLayout, &w, 1);
    vkCmdDraw(cb, 3, 1, 0, 0);
    vkCmdEndRendering(cb);
    // the device's draws bind their own pipeline and push their whole descriptor set again (and set their dynamic state:
    // the copy pipeline's static state replaced some)
    m_boundPipe = VK_NULL_HANDLE;
    ForgetBufferBinds();
    m_dynValid = false;
    m_uboBound = m_texPushed = false;
    m_dirtyVsF = m_dirtyPsF = m_dirtyVsIB = m_dirtyPsIB = m_dirtyDriver = true;
    m_dirtyTex = 0xFFFFFu;
    MarkUsed(&src);
    MarkUsed(&dst);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Snapdragon Game Super Resolution 1 (Qualcomm, BSD-3-Clause; github.com/SnapdragonStudios/snapdragon-gsr, v1
// sgsr1_shader_mobile.frag, RGBA mode): a single-pass spatial upscaler made for mobile GPUs. A full-screen triangle
// over the destination; each pixel takes the bilinear sample, and where the green channel shows an edge, a 12-tap
// Lanczos-like filter sharpens it. The 3D scene at Render Resolution is upscaled with it (RB_UpscaleScene)
namespace
{
struct SgsrPipes
{
    VkPipelineLayout layout = VK_NULL_HANDLE; // the copy's set, push constants for both stages (uv; sharpness)
    VkShaderModule fs = VK_NULL_HANDLE;
    std::unordered_map<uint64_t, VkPipeline> pipes; // by format
    bool failed = false;
};
SgsrPipes g_sgsr;

const char *kSgsrFs = R"(#version 450
// Snapdragon Game Super Resolution 1 - Copyright (c) 2023-2025, Qualcomm Innovation Center, Inc. All rights reserved.
// SPDX-License-Identifier: BSD-3-Clause (the sgsr1_shader_mobile.frag shader, RGBA mode, ported to Vulkan here)
layout(set = 0, binding = 0) uniform sampler2D ps0;
layout(push_constant) uniform P { layout(offset = 16) vec4 sharp; } pc; // x: edge sharpness (2.0 = Qualcomm's)
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 out_Target0;
float fastLanczos2(float x)
{
    float wA = x - 4.0;
    float wB = x * wA - wA;
    wA *= wA;
    return wB * wA;
}
vec2 weightY(float dx, float dy, float c, float std)
{
    float x = ((dx * dx) + (dy * dy)) * 0.55 + clamp(abs(c) * std, 0.0, 1.0);
    float w = fastLanczos2(x);
    return vec2(w, w * c);
}
void main()
{
    const int mode = 1;
    const float edgeThreshold = 8.0 / 255.0;
    float edgeSharpness = pc.sharp.x;
    vec2 size = vec2(textureSize(ps0, 0));
    vec4 ViewportInfo = vec4(1.0 / size, size);
    vec4 color;
    color.xyz = textureLod(ps0, v_uv, 0.0).xyz;
    vec2 imgCoord = ((v_uv * ViewportInfo.zw) + vec2(-0.5, 0.5));
    vec2 imgCoordPixel = floor(imgCoord);
    vec2 coord = (imgCoordPixel * ViewportInfo.xy);
    vec2 pl = (imgCoord + (-imgCoordPixel));
    vec4 left = textureGather(ps0, coord, mode);
    float edgeVote = abs(left.z - left.y) + abs(color[mode] - left.y) + abs(color[mode] - left.z);
    if (edgeVote > edgeThreshold)
    {
        coord.x += ViewportInfo.x;
        vec4 right = textureGather(ps0, coord + vec2(ViewportInfo.x, 0.0), mode);
        vec4 upDown;
        upDown.xy = textureGather(ps0, coord + vec2(0.0, -ViewportInfo.y), mode).wz;
        upDown.zw = textureGather(ps0, coord + vec2(0.0, ViewportInfo.y), mode).yx;
        float mean = (left.y + left.z + right.x + right.w) * 0.25;
        left = left - vec4(mean);
        right = right - vec4(mean);
        upDown = upDown - vec4(mean);
        color.w = color[mode] - mean;
        float sum = (((((abs(left.x) + abs(left.y)) + abs(left.z)) + abs(left.w)) +
                      (((abs(right.x) + abs(right.y)) + abs(right.z)) + abs(right.w))) +
                     (((abs(upDown.x) + abs(upDown.y)) + abs(upDown.z)) + abs(upDown.w)));
        float std = 2.181818 / sum;
        vec2 aWY = weightY(pl.x, pl.y + 1.0, upDown.x, std);
        aWY += weightY(pl.x - 1.0, pl.y + 1.0, upDown.y, std);
        aWY += weightY(pl.x - 1.0, pl.y - 2.0, upDown.z, std);
        aWY += weightY(pl.x, pl.y - 2.0, upDown.w, std);
        aWY += weightY(pl.x + 1.0, pl.y - 1.0, left.x, std);
        aWY += weightY(pl.x, pl.y - 1.0, left.y, std);
        aWY += weightY(pl.x, pl.y, left.z, std);
        aWY += weightY(pl.x + 1.0, pl.y, left.w, std);
        aWY += weightY(pl.x - 1.0, pl.y - 1.0, right.x, std);
        aWY += weightY(pl.x - 2.0, pl.y - 1.0, right.y, std);
        aWY += weightY(pl.x - 2.0, pl.y, right.z, std);
        aWY += weightY(pl.x - 1.0, pl.y, right.w, std);
        float finalY = aWY.y / aWY.x;
        float maxY = max(max(left.y, left.z), max(right.x, right.w));
        float minY = min(min(left.y, left.z), min(right.x, right.w));
        finalY = clamp(edgeSharpness * finalY, minY, maxY);
        float deltaY = finalY - color.w;
        deltaY = clamp(deltaY, -23.0 / 255.0, 23.0 / 255.0);
        color.xyz = clamp(color.xyz + deltaY, 0.0, 1.0);
    }
    out_Target0 = vec4(color.xyz, 1.0);
}
)";

VkPipeline SgsrPipe(VkFormat fmt)
{
    auto it = g_sgsr.pipes.find((uint64_t)fmt);
    if (it != g_sgsr.pipes.end())
        return it->second;
    VkPipelineShaderStageCreateInfo st[2] = {};
    st[0] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, g_copy.vs, "main" };
    st[1] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, g_sgsr.fs, "main" };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
    VkPipelineColorBlendAttachmentState ba = {};
    ba.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo bs = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    bs.attachmentCount = 1;
    bs.pAttachments = &ba;
    const VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dy = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    dy.dynamicStateCount = 2;
    dy.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo rci = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
    rci.colorAttachmentCount = 1;
    rci.pColorAttachmentFormats = &fmt;
    VkGraphicsPipelineCreateInfo gi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    gi.pNext = &rci;
    gi.stageCount = 2;
    gi.pStages = st;
    gi.pVertexInputState = &vi;
    gi.pInputAssemblyState = &ia;
    gi.pViewportState = &vp;
    gi.pRasterizationState = &rs;
    gi.pMultisampleState = &ms;
    gi.pDepthStencilState = &ds;
    gi.pColorBlendState = &bs;
    gi.pDynamicState = &dy;
    gi.layout = g_sgsr.layout;
    VkPipeline p = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(g_vk.dev, g_vk.pipelineCache, 1, &gi, nullptr, &p) != VK_SUCCESS)
        p = VK_NULL_HANDLE;
    g_sgsr.pipes[(uint64_t)fmt] = p;
    return p;
}
} // namespace

bool Device::DrawSgsr(Image &src, Image &dst, float edgeSharpness)
{
    if (g_sgsr.failed || src.depth || dst.depth || src.samples != 1 || dst.samples != 1 || !CopySetup())
        return false;
    if (!g_sgsr.fs)
    {
        std::string err;
        g_sgsr.fs = CompileModule(kSgsrFs, true, "bo1vk_sgsr1.frag", &err);
        VkPushConstantRange pr = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32 };
        VkPipelineLayoutCreateInfo pl = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        pl.setLayoutCount = 1;
        pl.pSetLayouts = &g_copy.setLayout;
        pl.pushConstantRangeCount = 1;
        pl.pPushConstantRanges = &pr;
        if (!g_sgsr.fs || vkCreatePipelineLayout(g_vk.dev, &pl, nullptr, &g_sgsr.layout) != VK_SUCCESS)
        {
            Log("SGSR: the upscaler could not be made (%s): a plain stretch instead", err.c_str());
            g_sgsr.failed = true;
            return false;
        }
        Log("SGSR: Snapdragon Game Super Resolution 1 upscales the 3D scene");
    }
    const VkFormat fmt = dst.AttachFormat(false);
    const VkPipeline pipe = SgsrPipe(fmt);
    if (!pipe)
    {
        g_sgsr.failed = true;
        return false;
    }
    EndPass();
    VkCommandBuffer cb = MainCmd();
    VkRenderingAttachmentInfo ca = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
    ca.imageView = dst.AttachView(0, 0, false);
    ca.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    ca.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; // every pixel is written
    ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO };
    ri.renderArea = { { 0, 0 }, { dst.w, dst.h } };
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &ca;
    vkCmdBeginRendering(cb, &ri);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    VkViewport vp = { 0.0f, 0.0f, (float)dst.w, (float)dst.h, 0.0f, 1.0f };
    VkRect2D sc = { { 0, 0 }, { dst.w, dst.h } };
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdSetScissor(cb, 0, 1, &sc);
    const float pcv[8] = { 0.0f, 0.0f, 1.0f, 1.0f, edgeSharpness, 0.0f, 0.0f, 0.0f };
    vkCmdPushConstants(cb, g_sgsr.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 32, pcv);
    VkDescriptorImageInfo ii = { g_copy.linear, src.SampleView(false), VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet w = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
    w.dstBinding = 0;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &ii;
    BindOneOff(cb, g_sgsr.layout, g_copy.setLayout, &w, 1);
    vkCmdDraw(cb, 3, 1, 0, 0);
    vkCmdEndRendering(cb);
    // what follows (the HUD's pass loads the back buffer) sees the upscaled scene, as after StretchRect
    Barrier();
    m_boundPipe = VK_NULL_HANDLE;
    ForgetBufferBinds();
    m_dynValid = false;
    m_uboBound = m_texPushed = false;
    m_dirtyVsF = m_dirtyPsF = m_dirtyVsIB = m_dirtyPsIB = m_dirtyDriver = true;
    m_dirtyTex = 0xFFFFFu;
    MarkUsed(&src);
    MarkUsed(&dst);
    return true;
}

bool Device::UpscaleSgsr(IDirect3DSurface9 *srcS, IDirect3DSurface9 *dstS, float edgeSharpness)
{
    DEVLOCK;
    Surface *src = static_cast<Surface *>(srcS), *dst = static_cast<Surface *>(dstS);
    if (!src || !dst || !src->m_img || !dst->m_img || src->m_level || dst->m_level || src->m_layer || dst->m_layer)
        return false;
    return DrawSgsr(*src->m_img, *dst->m_img, edgeSharpness);
}

// ---------------------------------------------------------------------------------------------------------------------
// VR: a scope's picture on its lens. The scope's own view of the world (drawn small, zoomed: bo1_vr.cpp RenderStereo) is
// drawn over an eye's finished picture as a disc where that eye sees the lens: its rim darkened, the eye box's shadow
// closing in as the eye leaves the scope's axis, a reticle across it
namespace
{
struct ScopePipes
{
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkShaderModule fs = VK_NULL_HANDLE;
    std::unordered_map<uint64_t, VkPipeline> pipes;
    bool failed = false;
};
ScopePipes g_scope;

const char *kScopeFs = R"(#version 450
layout(set = 0, binding = 0) uniform sampler2D src;
// a: brightness, the eye box's shadow offset (x, y: of the disc's radius), the reticle (0 / 1); b: the disc's radius
// (px), its turn's cosine and sine
layout(push_constant) uniform P { layout(offset = 16) vec4 a; vec4 b; } pc;
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o;
void main()
{
    vec2 sc = v_uv * 2.0 - 1.0;
    float d = length(sc);
    if (d > 1.0)
        discard;
    // (the scope's own picture turned as the gun is rolled against the eye: b.yz its cosine and sine)
    vec2 c = vec2(pc.b.y * sc.x + pc.b.z * sc.y, -pc.b.z * sc.x + pc.b.y * sc.y);
    vec3 col = textureLod(src, c * 0.5 + 0.5, 0.0).rgb;
    // the eye box: off the scope's axis, its shadow closes over the picture from the side the eye has gone
    float s = length(c + pc.a.yz);
    col *= (1.0 - smoothstep(0.62, 0.98, s)) * pc.a.x;
    // the lens's rim
    col *= 1.0 - 0.7 * smoothstep(0.86, 1.0, d);
    if (pc.a.w > 0.5)
    {
        // a duplex reticle: a fine cross at the centre, thick posts outside
        float px = 1.0 / max(pc.b.x, 1.0);
        float ax = abs(c.x), ay = abs(c.y);
        float wx = ax > 0.5 ? 3.5 * px : 0.9 * px;
        float wy = ay > 0.5 ? 3.5 * px : 0.9 * px;
        float on = max(1.0 - smoothstep(wy, wy + px, ax), 1.0 - smoothstep(wx, wx + px, ay));
        col = mix(col, vec3(0.0), on);
    }
    o = vec4(col, 1.0);
}
)";

VkPipeline ScopePipe(VkFormat fmt)
{
    auto it = g_scope.pipes.find((uint64_t)fmt);
    if (it != g_scope.pipes.end())
        return it->second;
    VkPipelineShaderStageCreateInfo st[2] = {};
    st[0] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, g_copy.vs, "main" };
    st[1] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, g_scope.fs, "main" };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
    VkPipelineColorBlendAttachmentState ba = {};
    ba.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo bs = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    bs.attachmentCount = 1;
    bs.pAttachments = &ba;
    const VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dy = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    dy.dynamicStateCount = 2;
    dy.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo rci = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
    rci.colorAttachmentCount = 1;
    rci.pColorAttachmentFormats = &fmt;
    VkGraphicsPipelineCreateInfo gi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    gi.pNext = &rci;
    gi.stageCount = 2;
    gi.pStages = st;
    gi.pVertexInputState = &vi;
    gi.pInputAssemblyState = &ia;
    gi.pViewportState = &vp;
    gi.pRasterizationState = &rs;
    gi.pMultisampleState = &ms;
    gi.pDepthStencilState = &ds;
    gi.pColorBlendState = &bs;
    gi.pDynamicState = &dy;
    gi.layout = g_scope.layout;
    VkPipeline p = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(g_vk.dev, g_vk.pipelineCache, 1, &gi, nullptr, &p) != VK_SUCCESS)
        p = VK_NULL_HANDLE;
    g_scope.pipes[(uint64_t)fmt] = p;
    return p;
}
} // namespace

bool Device::DrawScope(Image &src, Image &dst, const float p[10])
{
    if (g_scope.failed || src.depth || dst.depth || src.samples != 1 || dst.samples != 1 || !CopySetup())
        return false;
    if (!g_scope.fs)
    {
        std::string err;
        g_scope.fs = CompileModule(kScopeFs, true, "bo1vk_scope.frag", &err);
        VkPushConstantRange pr = { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 48 };
        VkPipelineLayoutCreateInfo pl = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
        pl.setLayoutCount = 1;
        pl.pSetLayouts = &g_copy.setLayout;
        pl.pushConstantRangeCount = 1;
        pl.pPushConstantRanges = &pr;
        if (!g_scope.fs || vkCreatePipelineLayout(g_vk.dev, &pl, nullptr, &g_scope.layout) != VK_SUCCESS)
        {
            Log("scope: the lens pass could not be made (%s)", err.c_str());
            g_scope.failed = true;
            return false;
        }
    }
    const float cx = p[0], cy = p[1], rx = p[2], ry = p[3];
    if (rx < 2.0f || ry < 2.0f)
        return false;
    // (the disc's square, clipped to the picture)
    const int x0 = std::max(0, (int)floorf(cx - rx)), y0 = std::max(0, (int)floorf(cy - ry));
    const int x1 = std::min((int)dst.w, (int)ceilf(cx + rx)), y1 = std::min((int)dst.h, (int)ceilf(cy + ry));
    if (x1 <= x0 || y1 <= y0)
        return false;
    const VkFormat fmt = dst.AttachFormat(false);
    const VkPipeline pipe = ScopePipe(fmt);
    if (!pipe)
    {
        g_scope.failed = true;
        return false;
    }
    EndPass();
    VkCommandBuffer cb = MainCmd();
    VkRenderingAttachmentInfo ca = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
    ca.imageView = dst.AttachView(0, 0, false);
    ca.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    ca.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD; // (the eye's picture around the disc kept)
    ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO };
    ri.renderArea = { { x0, y0 }, { (uint32_t)(x1 - x0), (uint32_t)(y1 - y0) } };
    ri.layerCount = 1;
    ri.colorAttachmentCount = 1;
    ri.pColorAttachments = &ca;
    vkCmdBeginRendering(cb, &ri);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    VkViewport vp = { cx - rx, cy - ry, 2.0f * rx, 2.0f * ry, 0.0f, 1.0f };
    VkRect2D sc = ri.renderArea;
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdSetScissor(cb, 0, 1, &sc);
    const float pcv[12] = { 0.0f, 0.0f, 1.0f, 1.0f, p[4], p[5], p[6], p[7], std::min(rx, ry), p[8], p[9], 0.0f };
    vkCmdPushConstants(cb, g_scope.layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, 48, pcv);
    VkDescriptorImageInfo ii = { g_copy.linear, src.SampleView(false), VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet w = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
    w.dstBinding = 0;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &ii;
    BindOneOff(cb, g_scope.layout, g_copy.setLayout, &w, 1);
    vkCmdDraw(cb, 3, 1, 0, 0);
    vkCmdEndRendering(cb);
    Barrier();
    m_boundPipe = VK_NULL_HANDLE;
    ForgetBufferBinds();
    m_dynValid = false;
    m_uboBound = m_texPushed = false;
    m_dirtyVsF = m_dirtyPsF = m_dirtyVsIB = m_dirtyPsIB = m_dirtyDriver = true;
    m_dirtyTex = 0xFFFFFu;
    MarkUsed(&src);
    MarkUsed(&dst);
    return true;
}

bool Device::ScopeOnLens(IDirect3DSurface9 *srcS, IDirect3DSurface9 *dstS, const float p[10])
{
    DEVLOCK;
    Surface *src = static_cast<Surface *>(srcS), *dst = static_cast<Surface *>(dstS);
    if (!src || !dst || !src->m_img || !dst->m_img || src->m_level || dst->m_level || src->m_layer || dst->m_layer)
        return false;
    return DrawScope(*src->m_img, *dst->m_img, p);
}

// ---------------------------------------------------------------------------------------------------------------------
// Snapdragon Game Super Resolution 2 (Qualcomm, BSD-3-Clause; github.com/SnapdragonStudios/snapdragon-gsr, v2
// glsl_2_pass_fs): a temporal upscaler made for Adreno. The scene is drawn with a different sub-pixel jitter each frame
// (r_scene.cpp R_ApplyUpscaleJitter); the Convert pass works out each pixel's camera motion from the scene's depth and
// how far it may be trusted (depth clip); the Upscale pass blends a Lanczos upsample of this frame with last frame's
// output moved along that motion. The output is kept (the history) and copied to the back buffer.
namespace
{
struct Sgsr2Pipes
{
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE; // three samplers
    VkPipelineLayout layout = VK_NULL_HANDLE;         // + 128 bytes of push constants (the parameters)
    VkShaderModule vs = VK_NULL_HANDLE, convert = VK_NULL_HANDLE, upscale = VK_NULL_HANDLE;
    std::unordered_map<uint64_t, VkPipeline> pipes; // by pass and format
    std::shared_ptr<Image> mdc, hist[2];           // motion / depth clip (render size); history (display size)
    int cur = 0;
    bool failed = false;
};
Sgsr2Pipes g_s2;

const char *kS2Vs = R"(#version 450
layout(location = 0) out vec2 texCoord;
void main()
{
    vec2 t = vec2((gl_VertexIndex << 1) & 2, gl_VertexIndex & 2);
    texCoord = t;
    gl_Position = vec4(t * 2.0 - 1.0, 0.0, 1.0);
}
)";

#define BO1_S2_PARAMS R"(
layout(push_constant) uniform Params
{
    mat4 clipToPrevClip;
    vec2 renderSize;
    vec2 outputSize;
    vec2 renderSizeRcp;
    vec2 outputSizeRcp;
    vec2 jitterOffset;
    vec2 scaleRatio;
    vec2 extra;              // convert: the jitter in NDC; upscale: x = reset
    float cameraFovAngleHor;
    float minLerpContribution;
} params;
)"

// Convert (after sgsr2_convert.fs; Copyright (c) 2024, Qualcomm Innovation Center, Inc., BSD-3-Clause): the depth
// clip as Qualcomm's; the motion from the scene's depth and the camera, as the engine's depth has it (the viewmodel
// squeezed into [0, 1/64], moving with the camera; the world in the rest)
const char *kS2Convert = "#version 450\n" BO1_S2_PARAMS R"(
layout(set = 0, binding = 0) uniform sampler2D InputDepth;
layout(location = 0) in vec2 texCoord;
layout(location = 0) out vec4 MotionDepthClipAlphaBuffer;
void main()
{
    vec2 gatherCoord = texCoord - vec2(0.5) * params.renderSizeRcp;
    vec4 btmLeft = textureGather(InputDepth, gatherCoord, 0);
    vec2 v10 = vec2(params.renderSizeRcp.x * 2.0, 0.0);
    vec4 btmRight = textureGather(InputDepth, (gatherCoord + v10), 0);
    vec2 v12 = vec2(0.0, params.renderSizeRcp.y * 2.0);
    vec4 topLeft = textureGather(InputDepth, (gatherCoord + v12), 0);
    vec2 v14 = vec2(params.renderSizeRcp.x * 2.0, params.renderSizeRcp.y * 2.0);
    vec4 topRight = textureGather(InputDepth, (gatherCoord + v14), 0);
    float maxC = min(min(min(btmLeft.z, btmRight.w), topLeft.y), topRight.x);
    float btmLeft4 = min(min(min(btmLeft.y, btmLeft.x), btmLeft.z), btmLeft.w);
    float btmLeftMax9 = min(topLeft.x, min(min(maxC, btmLeft4), btmRight.x));
    float depthclip = 0.0;
    if (maxC < 1.0 - 1.0e-05)
    {
        float btmRight4 = min(min(min(btmRight.y, btmRight.x), btmRight.z), btmRight.w);
        float topLeft4 = min(min(min(topLeft.y, topLeft.x), topLeft.z), topLeft.w);
        float topRight4 = min(min(min(topRight.y, topRight.x), topRight.z), topRight.w);
        float Wdepth = 0.0;
        float Ksep = 1.37e-05;
        float Kfov = params.cameraFovAngleHor;
        float diagonal_length = length(params.renderSize);
        float Ksep_Kfov_diagonal = Ksep * Kfov * diagonal_length;
        float Depthsep = Ksep_Kfov_diagonal * (1.0 - maxC);
        float EPSILON = 1.19e-07;
        Wdepth += clamp((Depthsep / (abs(maxC - btmLeft4) + EPSILON)), 0.0, 1.0);
        Wdepth += clamp((Depthsep / (abs(maxC - btmRight4) + EPSILON)), 0.0, 1.0);
        Wdepth += clamp((Depthsep / (abs(maxC - topLeft4) + EPSILON)), 0.0, 1.0);
        Wdepth += clamp((Depthsep / (abs(maxC - topRight4) + EPSILON)), 0.0, 1.0);
        depthclip = clamp(1.0 - Wdepth * 0.25, 0.0, 1.0);
    }
    vec2 motion = vec2(0.0);
    const float kViewmodelFar = 1.0 / 64.0;
    float d = btmLeftMax9;
    if (d > kViewmodelFar)
    {
        float z = (d - kViewmodelFar) * (64.0 / 63.0);
        vec2 ndc = vec2(2.0 * texCoord.x - 1.0, 1.0 - 2.0 * texCoord.y);
        vec4 prev = params.clipToPrevClip * vec4(ndc, z, 1.0);
        if (prev.w > 1e-6)
            motion = (ndc - params.extra) - prev.xy / prev.w;
    }
    else
        depthclip = 1.0; // the viewmodel moves on its own (sway, recoil): no history for it (it would smear)
    if (any(isnan(motion)) || any(isinf(motion)) || any(greaterThan(abs(motion), vec2(2.0))))
        motion = vec2(0.0);
    MotionDepthClipAlphaBuffer = vec4(motion, depthclip, 0.0);
}
)";

// Upscale (sgsr2_upscale.fs, REQUEST_NDC_Y_UP; Copyright (c) 2024, Qualcomm Innovation Center, Inc., BSD-3-Clause)
const char *kS2Upscale = "#version 450\n" BO1_S2_PARAMS R"(
layout(set = 0, binding = 0) uniform sampler2D PrevOutput;
layout(set = 0, binding = 1) uniform sampler2D MotionDepthClipAlphaBuffer;
layout(set = 0, binding = 2) uniform sampler2D InputColor;
layout(location = 0) in vec2 texCoord;
layout(location = 0) out vec4 Output;
float FastLanczos(float base)
{
    float y = base - 1.0;
    float y2 = y * y;
    float y_temp = 0.75 * y + y2;
    return y_temp * y2;
}
vec3 Fetch(ivec2 p)
{
    return texelFetch(InputColor, clamp(p, ivec2(0), ivec2(params.renderSize) - 1), 0).xyz;
}
void Tap(vec3 samplecolor, vec2 baseoffset, float kernelbias2, float curvebias, inout vec4 Upsampledcw,
         inout vec3 rectboxmin, inout vec3 rectboxmax, inout vec3 rectboxcenter, inout vec3 rectboxvar,
         inout float rectboxweight)
{
    float baseoffset_dot = dot(baseoffset, baseoffset);
    float base = clamp(baseoffset_dot * kernelbias2, 0.0, 1.0);
    float weight = FastLanczos(base);
    Upsampledcw += vec4(samplecolor * weight, weight);
    float boxweight = exp(baseoffset_dot * curvebias);
    rectboxmin = min(rectboxmin, samplecolor);
    rectboxmax = max(rectboxmax, samplecolor);
    vec3 wsample = samplecolor * boxweight;
    rectboxcenter += wsample;
    rectboxvar += (samplecolor * wsample);
    rectboxweight += boxweight;
}
void main()
{
    float Biasmax_viewportXScale = params.scaleRatio.x;
    float scalefactor = params.scaleRatio.y;
    vec2 Hruv = texCoord;
    vec2 Jitteruv;
    Jitteruv.x = clamp(Hruv.x + (params.jitterOffset.x * params.renderSizeRcp.x), 0.0, 1.0);
    Jitteruv.y = clamp(Hruv.y + (params.jitterOffset.y * params.renderSizeRcp.y), 0.0, 1.0);
    ivec2 InputPos = ivec2(Jitteruv * params.renderSize);
    vec3 mda = textureLod(MotionDepthClipAlphaBuffer, Jitteruv, 0.0).xyz;
    vec2 Motion = mda.xy;
    vec2 PrevUV;
    PrevUV.x = clamp(-0.5 * Motion.x + Hruv.x, 0.0, 1.0);
    PrevUV.y = clamp(0.5 * Motion.y + Hruv.y, 0.0, 1.0);
    float depthfactor = mda.z;
    vec3 HistoryColor = textureLod(PrevOutput, PrevUV, 0.0).xyz;
    if (any(isnan(HistoryColor)) || any(isinf(HistoryColor)))
        HistoryColor = vec3(0.0); // (a new history's memory is undefined)
    vec4 Upsampledcw = vec4(0.0);
    float biasmax = Biasmax_viewportXScale;
    float biasmin = max(1.0, 0.3 + 0.3 * biasmax);
    float biasfactor = 0.25 * depthfactor;
    float kernelbias = mix(biasmax, biasmin, biasfactor);
    float motion_viewport_len = length(Motion * params.outputSize);
    float curvebias = mix(-2.0, -3.0, clamp(motion_viewport_len * 0.02, 0.0, 1.0));
    vec3 rectboxcenter = vec3(0.0);
    vec3 rectboxvar = vec3(0.0);
    float rectboxweight = 0.0;
    vec2 srcpos = vec2(InputPos) + vec2(0.5) - params.jitterOffset;
    kernelbias *= 0.5;
    float kernelbias2 = kernelbias * kernelbias;
    vec2 srcpos_srcOutputPos = srcpos - Hruv * params.renderSize;
    vec3 topMid = Fetch(InputPos + ivec2(0, 1));
    vec3 rectboxmin = topMid, rectboxmax = topMid;
    Tap(topMid, srcpos_srcOutputPos + vec2(0.0, 1.0), kernelbias2, curvebias, Upsampledcw, rectboxmin, rectboxmax,
        rectboxcenter, rectboxvar, rectboxweight);
    Tap(Fetch(InputPos + ivec2(1, 0)), srcpos_srcOutputPos + vec2(1.0, 0.0), kernelbias2, curvebias, Upsampledcw,
        rectboxmin, rectboxmax, rectboxcenter, rectboxvar, rectboxweight);
    Tap(Fetch(InputPos + ivec2(-1, 0)), srcpos_srcOutputPos + vec2(-1.0, 0.0), kernelbias2, curvebias, Upsampledcw,
        rectboxmin, rectboxmax, rectboxcenter, rectboxvar, rectboxweight);
    vec3 centerMid = Fetch(InputPos);
    Tap(centerMid, srcpos_srcOutputPos, kernelbias2, curvebias, Upsampledcw, rectboxmin, rectboxmax,
        rectboxcenter, rectboxvar, rectboxweight);
    Tap(Fetch(InputPos + ivec2(0, -1)), srcpos_srcOutputPos + vec2(0.0, -1.0), kernelbias2, curvebias, Upsampledcw,
        rectboxmin, rectboxmax, rectboxcenter, rectboxvar, rectboxweight);
    rectboxweight = 1.0 / rectboxweight;
    rectboxcenter *= rectboxweight;
    rectboxvar *= rectboxweight;
    rectboxvar = sqrt(abs(rectboxvar - rectboxcenter * rectboxcenter));
    // (the Lanczos lobes are negative in part: a weight sum near zero would blow up, so the centre sample then)
    Upsampledcw.xyz = Upsampledcw.w > 1e-3 ? Upsampledcw.xyz / Upsampledcw.w : centerMid;
    Upsampledcw.xyz = clamp(Upsampledcw.xyz, rectboxmin - vec3(0.075), rectboxmax + vec3(0.075));
    Upsampledcw.w = max(Upsampledcw.w, 0.0);
    Upsampledcw.w = Upsampledcw.w * (1.0 / 3.0);
    float baseupdate = 1.0 - depthfactor;
    baseupdate = min(baseupdate, mix(baseupdate, Upsampledcw.w * 10.0, clamp(10.0 * motion_viewport_len, 0.0, 1.0)));
    baseupdate = min(baseupdate, mix(baseupdate, Upsampledcw.w, clamp(motion_viewport_len * 0.05, 0.0, 1.0)));
    float basealpha = baseupdate;
    const float EPSILON = 1.192e-07;
    float boxscale = max(depthfactor, clamp(motion_viewport_len * 0.05, 0.0, 1.0));
    float boxsize = mix(scalefactor, 1.0, boxscale);
    vec3 sboxvar = rectboxvar * boxsize;
    vec3 boxmin = rectboxcenter - sboxvar;
    vec3 boxmax = rectboxcenter + sboxvar;
    rectboxmax = min(rectboxmax, boxmax);
    rectboxmin = max(rectboxmin, boxmin);
    vec3 clampedcolor = clamp(HistoryColor, rectboxmin, rectboxmax);
    float startLerpValue = params.minLerpContribution;
    if ((abs(mda.x) + abs(mda.y)) > 0.000001)
        startLerpValue = 0.0;
    float lerpcontribution = (any(greaterThan(rectboxmin, HistoryColor)) || any(greaterThan(HistoryColor, rectboxmax))) ? startLerpValue : 1.0;
    HistoryColor = mix(clampedcolor, HistoryColor, clamp(lerpcontribution, 0.0, 1.0));
    float basemin = min(basealpha, 0.1);
    basealpha = mix(basemin, basealpha, clamp(lerpcontribution, 0.0, 1.0));
    float alphasum = max(EPSILON, basealpha + Upsampledcw.w);
    float alpha = clamp(Upsampledcw.w / alphasum + params.extra.x, 0.0, 1.0);
    Upsampledcw.xyz = mix(HistoryColor, Upsampledcw.xyz, alpha);
    // never a colour outside the displayable range, nor a NaN, into the history (it would spread frame by frame)
    vec3 o = clamp(Upsampledcw.xyz, 0.0, 1.0);
    if (any(isnan(o)))
        o = centerMid;
    Output = vec4(o, 1.0);
}
)";

VkPipeline S2Pipe(int pass, VkFormat fmt)
{
    const uint64_t key = (uint64_t)fmt * 2 + (uint64_t)pass;
    auto it = g_s2.pipes.find(key);
    if (it != g_s2.pipes.end())
        return it->second;
    VkPipelineShaderStageCreateInfo st[2] = {};
    st[0] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, g_s2.vs, "main" };
    st[1] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT,
              pass ? g_s2.upscale : g_s2.convert, "main" };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
    VkPipelineColorBlendAttachmentState ba = {};
    ba.colorWriteMask = 0xF;
    VkPipelineColorBlendStateCreateInfo bs = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    bs.attachmentCount = 1;
    bs.pAttachments = &ba;
    const VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dy = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    dy.dynamicStateCount = 2;
    dy.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo rci = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
    rci.colorAttachmentCount = 1;
    rci.pColorAttachmentFormats = &fmt;
    VkGraphicsPipelineCreateInfo gi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    gi.pNext = &rci;
    gi.stageCount = 2;
    gi.pStages = st;
    gi.pVertexInputState = &vi;
    gi.pInputAssemblyState = &ia;
    gi.pViewportState = &vp;
    gi.pRasterizationState = &rs;
    gi.pMultisampleState = &ms;
    gi.pDepthStencilState = &ds;
    gi.pColorBlendState = &bs;
    gi.pDynamicState = &dy;
    gi.layout = g_s2.layout;
    VkPipeline p = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(g_vk.dev, g_vk.pipelineCache, 1, &gi, nullptr, &p) != VK_SUCCESS)
        p = VK_NULL_HANDLE;
    g_s2.pipes[key] = p;
    return p;
}

bool S2Setup()
{
    if (g_s2.layout)
        return true;
    if (g_s2.failed || !CopySetup())
        return false;
    std::string err;
    g_s2.vs = CompileModule(kS2Vs, false, "bo1vk_sgsr2.vert", &err);
    if (g_s2.vs)
        g_s2.convert = CompileModule(kS2Convert, true, "bo1vk_sgsr2_convert.frag", &err);
    if (g_s2.convert)
        g_s2.upscale = CompileModule(kS2Upscale, true, "bo1vk_sgsr2_upscale.frag", &err);
    VkDescriptorSetLayoutBinding b[3];
    for (uint32_t i = 0; i < 3; ++i)
        b[i] = { i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
    VkDescriptorSetLayoutCreateInfo sl = { VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
    sl.bindingCount = 3;
    sl.pBindings = b;
    VkPushConstantRange pr = { VK_SHADER_STAGE_FRAGMENT_BIT, 0, 128 };
    VkPipelineLayoutCreateInfo pl = { VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO };
    pl.setLayoutCount = 1;
    pl.pSetLayouts = &g_s2.setLayout;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges = &pr;
    if (!g_s2.upscale || vkCreateDescriptorSetLayout(g_vk.dev, &sl, nullptr, &g_s2.setLayout) != VK_SUCCESS ||
        vkCreatePipelineLayout(g_vk.dev, &pl, nullptr, &g_s2.layout) != VK_SUCCESS)
    {
        Log("SGSR2: the upscaler could not be made (%s)", err.c_str());
        g_s2.failed = true;
        g_s2.layout = VK_NULL_HANDLE;
        return false;
    }
    Log("SGSR2: Snapdragon Game Super Resolution 2 (temporal) upscales the 3D scene");
    return true;
}
} // namespace

bool Device::UpscaleSgsr2(IDirect3DSurface9 *colorS, IDirect3DBaseTexture9 *depthT, IDirect3DSurface9 *dstS,
                          const BO1VkSgsr2Params &prm)
{
    DEVLOCK;
    Surface *color = static_cast<Surface *>(colorS), *dst = static_cast<Surface *>(dstS);
    Texture *depthTex = depthT ? static_cast<Texture *>(static_cast<IDirect3DTexture9 *>(depthT)) : nullptr;
    if (!color || !dst || !depthTex || !color->m_img || !dst->m_img || !depthTex->m_img || !S2Setup())
        return false;
    Image &ci = *color->m_img, &di = *depthTex->m_img, &oi = *dst->m_img;
    if (ci.samples != 1 || oi.samples != 1 || di.samples != 1 || di.w != ci.w || di.h != ci.h)
        return false;
    bool reset = prm.reset != 0;
    if (!g_s2.mdc || g_s2.mdc->w != ci.w || g_s2.mdc->h != ci.h)
    {
        g_s2.mdc = CreateImage(D3DFMT_A16B16G16R16F, VK_IMAGE_VIEW_TYPE_2D, ci.w, ci.h, 1, 1, 1, true, false);
        reset = true;
    }
    if (!g_s2.hist[0] || g_s2.hist[0]->w != oi.w || g_s2.hist[0]->h != oi.h)
    {
        for (auto &h : g_s2.hist)
            h = CreateImage(D3DFMT_A16B16G16R16F, VK_IMAGE_VIEW_TYPE_2D, oi.w, oi.h, 1, 1, 1, true, false);
        reset = true;
    }
    if (!g_s2.mdc || !g_s2.hist[0] || !g_s2.hist[1])
        return false;
    Image &mdc = *g_s2.mdc, &prev = *g_s2.hist[g_s2.cur ^ 1], &out = *g_s2.hist[g_s2.cur];
    const VkPipeline convertPipe = S2Pipe(0, mdc.AttachFormat(false)), upscalePipe = S2Pipe(1, out.AttachFormat(false));
    if (!convertPipe || !upscalePipe)
    {
        g_s2.failed = true;
        return false;
    }
    struct
    {
        float toPrev[16];
        float renderSize[2], outputSize[2], renderSizeRcp[2], outputSizeRcp[2], jitterOffset[2], scaleRatio[2], extra[2];
        float fovH, minLerp;
    } pc = {};
    static_assert(sizeof(pc) == 128, "SGSR2 parameters: 128 bytes of push constants");
    memcpy(pc.toPrev, prm.toPrev, sizeof(pc.toPrev));
    pc.renderSize[0] = (float)ci.w;
    pc.renderSize[1] = (float)ci.h;
    pc.outputSize[0] = (float)oi.w;
    pc.outputSize[1] = (float)oi.h;
    pc.renderSizeRcp[0] = 1.0f / ci.w;
    pc.renderSizeRcp[1] = 1.0f / ci.h;
    pc.outputSizeRcp[0] = 1.0f / oi.w;
    pc.outputSizeRcp[1] = 1.0f / oi.h;
    pc.jitterOffset[0] = prm.jitterPx[0];
    pc.jitterOffset[1] = prm.jitterPx[1];
    pc.scaleRatio[0] = (float)oi.w / ci.w;
    pc.scaleRatio[1] = std::min(20.0f, powf((float)(oi.w * oi.h) / (float)(ci.w * ci.h), 3.0f));
    pc.fovH = prm.fovH;
    pc.minLerp = prm.minLerp;
    EndPass();
    Barrier();
    auto pass = [&](Image &target, VkPipeline pipe, const VkDescriptorImageInfo *imgs, uint32_t nImgs) {
        VkCommandBuffer cb = MainCmd();
        VkRenderingAttachmentInfo ca = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
        ca.imageView = target.AttachView(0, 0, false);
        ca.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
        ca.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        ca.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO };
        ri.renderArea = { { 0, 0 }, { target.w, target.h } };
        ri.layerCount = 1;
        ri.colorAttachmentCount = 1;
        ri.pColorAttachments = &ca;
        vkCmdBeginRendering(cb, &ri);
        vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
        VkViewport vp = { 0.0f, 0.0f, (float)target.w, (float)target.h, 0.0f, 1.0f };
        VkRect2D sc = { { 0, 0 }, { target.w, target.h } };
        vkCmdSetViewport(cb, 0, 1, &vp);
        vkCmdSetScissor(cb, 0, 1, &sc);
        vkCmdPushConstants(cb, g_s2.layout, VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
        VkWriteDescriptorSet w[3] = {};
        for (uint32_t i = 0; i < nImgs; ++i)
        {
            w[i] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
            w[i].dstBinding = i;
            w[i].descriptorCount = 1;
            w[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            w[i].pImageInfo = &imgs[i];
        }
        BindOneOff(cb, g_s2.layout, g_s2.setLayout, w, nImgs);
        vkCmdDraw(cb, 3, 1, 0, 0);
        vkCmdEndRendering(cb);
    };
    // Convert: motion and depth clip at render size
    pc.extra[0] = prm.jitterNdc[0];
    pc.extra[1] = prm.jitterNdc[1];
    {
        const VkDescriptorImageInfo imgs[1] = { { g_copy.nearest, di.SampleView(false), VK_IMAGE_LAYOUT_GENERAL } };
        pass(mdc, convertPipe, imgs, 1);
    }
    Barrier();
    // Upscale: this frame and the history into the new history
    pc.extra[0] = reset ? 1.0f : 0.0f;
    pc.extra[1] = 0.0f;
    {
        const VkDescriptorImageInfo imgs[3] = { { g_copy.linear, prev.SampleView(false), VK_IMAGE_LAYOUT_GENERAL },
                                                { g_copy.nearest, mdc.SampleView(false), VK_IMAGE_LAYOUT_GENERAL },
                                                { g_copy.nearest, ci.SampleView(false), VK_IMAGE_LAYOUT_GENERAL } };
        pass(out, upscalePipe, imgs, 3);
    }
    Barrier();
    m_boundPipe = VK_NULL_HANDLE;
    ForgetBufferBinds();
    m_dynValid = false;
    m_uboBound = m_texPushed = false;
    m_dirtyVsF = m_dirtyPsF = m_dirtyVsIB = m_dirtyPsIB = m_dirtyDriver = true;
    m_dirtyTex = 0xFFFFFu;
    MarkUsed(&ci);
    MarkUsed(&di);
    MarkUsed(&mdc);
    MarkUsed(&prev);
    MarkUsed(&out);
    // the new history onto the back buffer
    const RECT all = { 0, 0, (LONG)oi.w, (LONG)oi.h };
    const bool ok = DrawCopy(out, 0, all, oi, 0, 0, all, false);
    Barrier(); // as in DrawSgsr
    g_s2.cur ^= 1;
    return ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// RESZ for a multisampled depth buffer, drawn: a full-screen triangle writes sample 0 as its depth. A rendering scope
// with only a depth resolve in it (no draws) left the texture untouched on Adreno (tilers can skip such a scope), so
// depth of field read nothing but "far" and blurred the whole screen when aiming down sights
namespace
{
struct DepthResolvePipes
{
    VkShaderModule fs = VK_NULL_HANDLE;
    std::unordered_map<uint64_t, VkPipeline> pipes; // by depth format
    bool failed = false;
};
DepthResolvePipes g_dres;

VkPipeline DepthResolvePipe(VkFormat fmt, bool stencil)
{
    const uint64_t key = (uint64_t)fmt;
    auto it = g_dres.pipes.find(key);
    if (it != g_dres.pipes.end())
        return it->second;
    VkPipelineShaderStageCreateInfo st[2] = {};
    st[0] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, g_copy.vs, "main" };
    st[1] = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, g_dres.fs, "main" };
    VkPipelineVertexInputStateCreateInfo vi = { VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
    VkPipelineInputAssemblyStateCreateInfo ia = { VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO };
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vp = { VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO };
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs = { VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO };
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms = { VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO };
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds = { VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO };
    ds.depthTestEnable = VK_TRUE;
    ds.depthWriteEnable = VK_TRUE;
    ds.depthCompareOp = VK_COMPARE_OP_ALWAYS;
    VkPipelineColorBlendStateCreateInfo bs = { VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
    const VkDynamicState dyn[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dy = { VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO };
    dy.dynamicStateCount = 2;
    dy.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo rci = { VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO };
    rci.depthAttachmentFormat = fmt;
    rci.stencilAttachmentFormat = stencil ? fmt : VK_FORMAT_UNDEFINED;
    VkGraphicsPipelineCreateInfo gi = { VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO };
    gi.pNext = &rci;
    gi.stageCount = 2;
    gi.pStages = st;
    gi.pVertexInputState = &vi;
    gi.pInputAssemblyState = &ia;
    gi.pViewportState = &vp;
    gi.pRasterizationState = &rs;
    gi.pMultisampleState = &ms;
    gi.pDepthStencilState = &ds;
    gi.pColorBlendState = &bs;
    gi.pDynamicState = &dy;
    gi.layout = g_copy.layout;
    VkPipeline p = VK_NULL_HANDLE;
    if (vkCreateGraphicsPipelines(g_vk.dev, g_vk.pipelineCache, 1, &gi, nullptr, &p) != VK_SUCCESS)
        p = VK_NULL_HANDLE;
    g_dres.pipes[key] = p;
    return p;
}
} // namespace

bool Device::DrawDepthResolve(Image &src, Image &dst)
{
    if (!src.depth || !dst.depth || src.samples < 2 || dst.samples != 1 || src.w != dst.w || src.h != dst.h ||
        g_dres.failed || !CopySetup())
        return false;
    if (!g_dres.fs)
    {
        static const char *kFs = R"(#version 450
layout(set = 0, binding = 0) uniform sampler2DMS src;
void main() { gl_FragDepth = texelFetch(src, ivec2(gl_FragCoord.xy), 0).r; }
)";
        std::string err;
        g_dres.fs = CompileModule(kFs, true, "bo1vk_depth_resolve.frag", &err);
        if (!g_dres.fs)
        {
            Log("depth resolve shader: %s", err.c_str());
            g_dres.failed = true;
            return false;
        }
    }
    const VkPipeline pipe = DepthResolvePipe(dst.format, dst.stencil);
    if (!pipe)
    {
        g_dres.failed = true;
        return false;
    }
    EndPass();
    VkCommandBuffer cb = MainCmd();
    VkRenderingAttachmentInfo da = { VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO };
    da.imageView = dst.AttachView(0, 0, false);
    da.imageLayout = VK_IMAGE_LAYOUT_GENERAL;
    da.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; // every pixel is written
    da.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo ri = { VK_STRUCTURE_TYPE_RENDERING_INFO };
    ri.renderArea = { { 0, 0 }, { dst.w, dst.h } };
    ri.layerCount = 1;
    ri.pDepthAttachment = &da;
    if (dst.stencil)
        ri.pStencilAttachment = &da;
    vkCmdBeginRendering(cb, &ri);
    vkCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe);
    const VkViewport vp = { 0.0f, 0.0f, (float)dst.w, (float)dst.h, 0.0f, 1.0f };
    const VkRect2D sc = { { 0, 0 }, { dst.w, dst.h } };
    vkCmdSetViewport(cb, 0, 1, &vp);
    vkCmdSetScissor(cb, 0, 1, &sc);
    const float uv[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
    vkCmdPushConstants(cb, g_copy.layout, VK_SHADER_STAGE_VERTEX_BIT, 0, 16, uv);
    VkDescriptorImageInfo ii = { g_copy.nearest, src.SampleView(false), VK_IMAGE_LAYOUT_GENERAL };
    VkWriteDescriptorSet w = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
    w.dstBinding = 0;
    w.descriptorCount = 1;
    w.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo = &ii;
    BindOneOff(cb, g_copy.layout, g_copy.setLayout, &w, 1);
    vkCmdDraw(cb, 3, 1, 0, 0);
    vkCmdEndRendering(cb);
    // as after DrawCopy: the device's next draw binds and pushes everything again
    m_boundPipe = VK_NULL_HANDLE;
    ForgetBufferBinds();
    m_dynValid = false;
    m_uboBound = m_texPushed = false;
    m_dirtyVsF = m_dirtyPsF = m_dirtyVsIB = m_dirtyPsIB = m_dirtyDriver = true;
    m_dirtyTex = 0xFFFFFu;
    return true;
}
} // namespace bo1vk
