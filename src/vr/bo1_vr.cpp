#include <chrono>
// BOZportable VR: stereo views (see bo1_vr.h)
#include "bo1_vr.h"

#include <cgame_mp/cg_local_mp.h>
#if defined(BO1Z_HAS_OPENXR)
#include "bo1_xr_vk.h"
#endif
#include <universal/dvar.h>
#include <win32/win_shared.h>

#include <algorithm>
#if defined(BO1Z_HAS_NATIVE_VK)
float BO1Vk_GpuFrameMs(); // (vulkan/vk_d3d9.cpp: the GPU's time per frame lately)
float BO1Vk_XrFrameMs();  // (... the headset's frames: from one to the next)
#endif
#include <cmath>
#include <cstddef>
#include <cstring>

namespace bo1vr
{
ProjectionOverride g_projection;

namespace
{
const float kInchesPerMetre = 39.3701f;

const dvar_s *PreviewDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterInt("vr_preview", 0, 0, 1, 0,
                              "VR groundwork: 1 draws the 3D view twice, side by side, as a headset's two eyes would see it "
                              "(no headset needed)");
    return d;
}

const dvar_s *IpdDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterFloat("vr_previewIpd", 64.0f, 40.0f, 80.0f, 1u,
                                "vr_preview: the distance between the simulated eyes, millimetres");
    return d;
}

const dvar_s *FoveationDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterInt("r_foveation", 0, 0, 2, 1u,
                              "Foveated rendering (native Vulkan renderer, GPUs with variable rate shading): 1 shades "
                              "coarser away from the view's (or each eye's lens) centre, 2 away from where the eyes look "
                              "(eye tracking; the centre without it)");
    return d;
}

const dvar_s *s_shareShadows; // (registered on the main thread: RenderStereo)

const dvar_s *ShareShadowsDvar()
{
    if (!s_shareShadows)
        s_shareShadows = _Dvar_RegisterBool("vr_shareShadows", true, 0,
                                            "VR: the second eye drawn with the first eye's shadow maps (the sun's and the "
                                            "spot lights'; the eyes are a few centimetres apart), not its own");
    return s_shareShadows;
}

const dvar_s *ScopeResDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterInt("vr_scope", 512, 0, 1024, 0,
                              "VR: a scope's picture on its lens, its own zoomed view of the world this many pixels "
                              "across (0: none, the lens as the model has it)");
    return d;
}

const dvar_s *FovInnerDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterFloat("r_foveationInner", 0.22f, 0.05f, 1.0f, 1u,
                                "Foveated rendering: full detail within this distance of the focus (fraction of the view's height)");
    return d;
}

const dvar_s *FovOuterDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterFloat("r_foveationOuter", 0.42f, 0.1f, 2.0f, 1u,
                                "Foveated rendering: half detail out to this distance, quarter beyond (fraction of the view's height)");
    return d;
}

const dvar_s *SimGazeDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterInt("vr_previewGaze", 0, 0, 1, 0,
                              "VR groundwork: 1 moves a simulated gaze around in a slow circle (eye-tracked foveation without "
                              "an eye tracker)");
    return d;
}

EyeFov s_lastFov[2];
bool s_haveFov;
bool s_gazeValid;
float s_gaze[2];

// one eye's refdef (the struct is large: kept out of the stack)
refdef_s s_eyeRefdef;
bool s_twoViews;
bool s_secondEye;
int s_currentEye = -1;

// per frame's data (the renderer keeps a few in flight): which of its views are which eye
struct FrameEyes
{
    const void *data;
    signed char eye[8];
    ScopeOnEye scope[2];
    bool scopeOn[2];
};
// (the scope's place in each eye, for the eye's view about to be made)
ScopeOnEye s_pendingScope[2];
bool s_pendingScopeOn[2];
FrameEyes s_frames[4];
} // namespace

void SetGaze(bool valid, float tanX, float tanY)
{
    s_gazeValid = valid;
    s_gaze[0] = tanX;
    s_gaze[1] = tanY;
}

const dvar_s *VrFoveationDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterInt("vr_foveation", 2, 0, 2, 1u,
                              "Foveated rendering in the headset: 0 off, 1 coarser away from each lens's centre, 2 away "
                              "from where the eyes look (eye tracking; the lens's centre without it). The flat screen: "
                              "r_foveation");
    return d;
}

float ResolutionScale()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterFloat("vr_resolution", 1.0f, 0.6f, 1.6f, 1u,
                                "VR: the eyes drawn at this times the headset's recommended size (taken as VR starts). Above 1 "
                                "is sharper where you look; eye-tracked foveation keeps the rest light");
    return std::clamp(d->current.value, 0.6f, 1.6f);
}

const dvar_s *FovAdaptiveDvar()
{
    static const dvar_s *d;
    if (!d)
        d = _Dvar_RegisterBool("vr_foveationAdaptive", true, 1u,
                               "VR: foveation's areas shrink when frames are missed, and come back to as set when they "
                               "aren't (the frame rate kept)");
    return d;
}

namespace
{
// adaptive foveation: the areas' scale (1: as set), moved each frame by the GPU's time against the display's
float s_fovAdapt = 1.0f;
// the gaze: where it was (tangents), how fast it moves (a saccade widens the full-detail area for a moment), and how
// often it's valid (reported)
float s_gazePrev[2], s_saccade;
unsigned s_gazeFrames, s_gazeValidFrames, s_gazeReportAt;
} // namespace

bool FoveationFor(int eye, float &cx, float &cy, float &inner, float &outer)
{
    // (the headset's eyes: vr_foveation; the flat view: r_foveation)
    const int mode = eye >= 0 ? VrFoveationDvar()->current.integer : FoveationDvar()->current.integer;
    if (mode == 0)
        return false;
    inner = FovInnerDvar()->current.value;
    outer = std::max(inner, FovOuterDvar()->current.value);
#if defined(BO1Z_HAS_OPENXR)
    if (eye >= 0 && bo1xr::Running())
    {
        // once a frame (the first eye): the areas' scale by the GPU's time, the gaze's movement
        if (eye == 0)
        {
#if defined(BO1Z_HAS_NATIVE_VK)
            const float gpu = BO1Vk_GpuFrameMs(), frame = BO1Vk_XrFrameMs();
#else
            const float gpu = 0.0f, frame = 0.0f;
#endif
            const float budget = bo1xr::FramePeriodMs();
            // the frames missed (they come later than the display's): the areas shrink quickly; on time, they come
            // back slowly to as set. (Not the GPU's time: a phone-class GPU slows its clock to fill each frame, so its
            // time says nothing of the room left; past as set is the resolution's to give: vr_resolution)
            if (FovAdaptiveDvar()->current.enabled && frame > 0.0f)
            {
                if (frame > budget * 1.08f)
                    s_fovAdapt -= 0.01f;
                else
                    s_fovAdapt += 0.002f;
                s_fovAdapt = std::clamp(s_fovAdapt, 0.6f, 1.0f);
            }
            else
                s_fovAdapt = 1.0f;
            ++s_gazeFrames;
            if (s_gazeValid)
            {
                ++s_gazeValidFrames;
                const float dx = s_gaze[0] - s_gazePrev[0], dy = s_gaze[1] - s_gazePrev[1];
                // (a jump of the eyes: the full-detail area widened, easing back over about a tenth of a second)
                s_saccade = std::max(s_saccade * 0.8f, std::min(0.12f, sqrtf(dx * dx + dy * dy) * 1.5f));
                s_gazePrev[0] = s_gaze[0];
                s_gazePrev[1] = s_gaze[1];
            }
            const unsigned now = (unsigned)Sys_Milliseconds();
            if (now - s_gazeReportAt > 10000)
            {
                Com_Printf(8, "[vr] foveation: %s; gaze valid %u%% of frames (now %.2f %.2f); areas x%.2f; frames %.2f ms of "
                              "%.2f (GPU %.2f)\n",
                           mode == 2 ? "eye-tracked" : "fixed", s_gazeFrames ? s_gazeValidFrames * 100u / s_gazeFrames : 0u,
                           s_gaze[0], s_gaze[1], s_fovAdapt, frame, budget, gpu);
                s_gazeReportAt = now;
                s_gazeFrames = s_gazeValidFrames = 0;
            }
        }
        // the eye tracker's focus is narrow and sure: a tighter full-detail area (its savings spent on the scale
        // above), widened during a saccade; without it, the lens's centre with the areas as set
        if (mode == 2 && s_gazeValid)
        {
            inner = inner * 0.75f + s_saccade;
            outer = outer * 0.85f + s_saccade;
        }
        inner *= s_fovAdapt;
        outer = std::max(inner + 0.05f, outer * s_fovAdapt);
    }
#endif
    cx = cy = 0.5f;
    EyeFov f = { -1.0f, 1.0f, 1.0f, -1.0f };
    if (eye >= 0 && eye < 2 && s_haveFov)
        f = s_lastFov[eye];
    // the focus as a direction (tangents): the eye's optical axis, or its gaze
    float tx = 0.0f, ty = 0.0f;
    if (mode == 2)
    {
        if (s_gazeValid)
        {
            tx = s_gaze[0];
            ty = s_gaze[1];
        }
        else if (SimGazeDvar()->current.integer)
        {
            static float t;
            t += 0.01f;
            tx = 0.35f * cosf(t) * (f.tanRight - f.tanLeft) * 0.5f;
            ty = 0.35f * sinf(t) * (f.tanUp - f.tanDown) * 0.5f;
        }
    }
    if (eye < 0)
    {
        // the flat view: its centre (or the gaze, from the centre, in tangents of half the view)
        cx = 0.5f + tx * 0.5f;
        cy = 0.5f - ty * 0.5f;
    }
    else
    {
        cx = (tx - f.tanLeft) / (f.tanRight - f.tanLeft);
        cy = (f.tanUp - ty) / (f.tanUp - f.tanDown);
    }
    cx = std::clamp(cx, 0.0f, 1.0f);
    cy = std::clamp(cy, 0.0f, 1.0f);
    return true;
}

int StereoMode()
{
#if defined(BO1Z_HAS_OPENXR)
    if (bo1xr::Running())
        return 2;
#endif
    return PreviewDvar()->current.integer != 0 ? 1 : 0;
}

#if defined(BO1Z_HAS_OPENXR)
namespace
{
// the headset's views for the frame being made (local space), and its head
bo1xr::View s_xrEyes[2], s_xrHead;
bool s_xrHave;
refdef_s s_headRefdef;

void QuatMul(const float a[4], const float b[4], float o[4])
{
    o[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    o[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    o[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    o[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
}
} // namespace
#endif

bool TwoViewsPerFrame()
{
    return s_twoViews;
}

bool RenderingSecondEye()
{
    return s_secondEye;
}

void NoteView(const void *frameData, int viewIndex)
{
    if (viewIndex < 0 || viewIndex >= 8)
        return;
    FrameEyes *f = nullptr;
    for (FrameEyes &e : s_frames)
        if (e.data == frameData)
            f = &e;
    if (!f)
    {
        static unsigned next;
        f = &s_frames[next++ % 4];
        f->data = frameData;
        memset(f->eye, -1, sizeof(f->eye));
    }
    if (viewIndex == 0)
    {
        memset(f->eye, -1, sizeof(f->eye)); // a new frame in this data
        f->scopeOn[0] = f->scopeOn[1] = false;
    }
    f->eye[viewIndex] = (signed char)s_currentEye;
    if (s_currentEye == 0 || s_currentEye == 1)
    {
        f->scope[s_currentEye] = s_pendingScope[s_currentEye];
        f->scopeOn[s_currentEye] = s_pendingScopeOn[s_currentEye];
    }
}

static int s_backendEye = -1;
void SetBackendEye(int eye)
{
    s_backendEye = eye;
}
int BackendEye()
{
    return s_backendEye;
}

static const dvar_s *s_scopeDebug;
int ScopeDebug()
{
    return s_scopeDebug ? s_scopeDebug->current.integer : 0;
}

bool ScopeForEye(const void *frameData, int eye, ScopeOnEye &out)
{
    if (eye < 0 || eye > 1)
        return false;
    for (const FrameEyes &e : s_frames)
        if (e.data == frameData)
        {
            if (!e.scopeOn[eye])
                return false;
            out = e.scope[eye];
            return true;
        }
    return false;
}

int EyeOfView(const void *frameData, int viewIndex)
{
    if (viewIndex < 0 || viewIndex >= 8)
        return -1;
    for (const FrameEyes &e : s_frames)
        if (e.data == frameData)
            return e.eye[viewIndex];
    return -1;
}

#if defined(BO1Z_HAS_OPENXR)
bool XrUpdate(bool force)
{
    if (s_xrHave && !force)
        return true;
    s_xrHave = bo1xr::LocateViews(s_xrEyes, s_xrHead);
    if (XrSimulated())
    {
        // (testing: a still head standing in the room's middle, looking ahead; the eyes 64 mm apart)
        if (!s_xrHave)
            for (bo1xr::View &e : s_xrEyes)
            {
                e.tanLeft = e.tanDown = -1.0f;
                e.tanRight = e.tanUp = 1.0f;
            }
        s_xrHead = {};
        if (!ReplayHead(s_xrHead.pos, s_xrHead.rot))
        {
            s_xrHead.pos[1] = 1.7f; // (the simulated poses' head; drawn at the game's eyes: XrHeadFrame)
            const float hp = -XrSimPitch() * 3.14159265f / 360.0f;
            // (testing: the head turned (yaw, left +) and moved aside, to see the hands from another side)
            float yaw = 0.0f, side = 0.0f;
            XrSimLook(yaw, side);
            const float hy = yaw * 3.14159265f / 360.0f;
            // yaw * pitch
            s_xrHead.rot[0] = cosf(hy) * sinf(hp);
            s_xrHead.rot[1] = sinf(hy) * cosf(hp);
            s_xrHead.rot[2] = -sinf(hy) * sinf(hp);
            s_xrHead.rot[3] = cosf(hy) * cosf(hp);
            s_xrHead.pos[0] = side;
        }
        for (int e = 0; e < 2; ++e)
        {
            const float off[3] = { e ? 0.032f : -0.032f, 0.0f, 0.0f };
            float w[3];
            RotateByQuat(s_xrHead.rot, off, w);
            for (int k = 0; k < 3; ++k)
                s_xrEyes[e].pos[k] = s_xrHead.pos[k] + w[k];
            memcpy(s_xrEyes[e].rot, s_xrHead.rot, sizeof(s_xrHead.rot));
        }
        s_xrHave = true;
    }
    return s_xrHave;
}

bool XrHead(Pose &head)
{
    if (!XrUpdate(false))
        return false;
    memcpy(head.pos, s_xrHead.pos, sizeof(head.pos));
    memcpy(head.rot, s_xrHead.rot, sizeof(head.rot));
    return true;
}
#endif

namespace
{
float s_bodyYaw, s_deltaYaw;
bool s_bodyYawSet;
} // namespace

void SetBodyYaw(float yaw, float deltaYaw)
{
    s_bodyYaw = yaw;
    s_deltaYaw = deltaYaw;
    s_bodyYawSet = true;
}

float DeltaYaw()
{
    return s_deltaYaw;
}

float BodyYaw()
{
    return s_bodyYaw;
}

bool GetStereoViews(const refdef_s *fd, StereoViews &out)
{
    memset(&out, 0, sizeof(out));
#if defined(BO1Z_HAS_OPENXR)
    if (StereoMode() == 2)
    {
        // the headset's eyes, relative to its head (this frame's, located once)
        if (!XrUpdate(false))
            return false;
        const float inv[4] = { -s_xrHead.rot[0], -s_xrHead.rot[1], -s_xrHead.rot[2], s_xrHead.rot[3] };
        for (int e = 0; e < 2; ++e)
        {
            const bo1xr::View &v = s_xrEyes[e];
            const float d[3] = { v.pos[0] - s_xrHead.pos[0], v.pos[1] - s_xrHead.pos[1], v.pos[2] - s_xrHead.pos[2] };
            RotateByQuat(inv, d, out.eye[e].pos);
            QuatMul(inv, v.rot, out.eye[e].rot);
            out.fov[e] = { v.tanLeft, v.tanRight, v.tanUp, v.tanDown };
        }
        return true;
    }
#endif
    if (StereoMode() != 1)
        return false;
    // the preview: two eyes looking straight ahead, IPD apart, each with half the window. The field of view is the
    // game's vertically; across, a headset's eye sees further out than in (its lenses are off-centre), so the outer
    // side gets 58% of each eye's width
    const float ipd = IpdDvar()->current.value * 0.001f;
    const float halfW = fd->width * 0.5f, h = (float)std::max(1u, fd->height);
    const float tanY = fd->tanHalfFovY;
    const float tanX = tanY * halfW / h; // each eye's half width, as a tangent
    for (int e = 0; e < 2; ++e)
    {
        Pose &p = out.eye[e];
        p.pos[0] = e == 0 ? -ipd * 0.5f : ipd * 0.5f;
        p.rot[3] = 1.0f;
        const float outer = tanX * 2.0f * 0.58f, inner = tanX * 2.0f * 0.42f;
        out.fov[e].tanLeft = e == 0 ? -outer : -inner;
        out.fov[e].tanRight = e == 0 ? inner : outer;
        out.fov[e].tanUp = tanY;
        out.fov[e].tanDown = -tanY;
    }
    return true;
}

bool ProjectForEye(const refdef_s *fd, int eye, const float world[3], float &u, float &v)
{
    StereoViews views;
    if (!fd || eye < 0 || eye > 1 || !GetStereoViews(fd, views))
        return false;
    float off[3];
    XrToGame(fd->viewaxis, views.eye[eye].pos, off);
    const float rel[3] = { world[0] - fd->vieworg[0] - off[0], world[1] - fd->vieworg[1] - off[1],
                           world[2] - fd->vieworg[2] - off[2] };
    const float z = rel[0] * fd->viewaxis[0][0] + rel[1] * fd->viewaxis[0][1] + rel[2] * fd->viewaxis[0][2];
    if (z < 1.0f)
        return false;
    const float x = -(rel[0] * fd->viewaxis[1][0] + rel[1] * fd->viewaxis[1][1] + rel[2] * fd->viewaxis[1][2]) / z;
    const float y = (rel[0] * fd->viewaxis[2][0] + rel[1] * fd->viewaxis[2][1] + rel[2] * fd->viewaxis[2][2]) / z;
    const EyeFov &f = views.fov[eye];
    u = (x - f.tanLeft) / (f.tanRight - f.tanLeft);
    v = (f.tanUp - y) / (f.tanUp - f.tanDown);
    return true; // in front (u, v may be outside 0..1: off the eye's view)
}

#if defined(BO1Z_HAS_OPENXR)
void XrHeadFrame(const float vieworg[3], const float (*viewaxis)[3], float org[3], float (*axis)[3])
{
    // the player's view turned only by its yaw (the head's own pitch and roll are the headset's), then the headset's
    // head pose in its local space (its start: the player's eyes)
    float fwd[3] = { viewaxis[0][0], viewaxis[0][1], 0.0f };
    if (s_bodyYawSet)
    {
        const float y = (s_bodyYaw + s_deltaYaw) * 3.14159265f / 180.0f; // (in the world)
        fwd[0] = cosf(y);
        fwd[1] = sinf(y);
    }
    const float l = sqrtf(fwd[0] * fwd[0] + fwd[1] * fwd[1]);
    if (l > 1e-4f)
    {
        fwd[0] /= l;
        fwd[1] /= l;
    }
    else
    {
        fwd[0] = 1.0f;
        fwd[1] = 0.0f;
    }
    const float base[3][3] = { { fwd[0], fwd[1], 0.0f }, { -fwd[1], fwd[0], 0.0f }, { 0.0f, 0.0f, 1.0f } };
    XrUpdate(false);
    float off[3];
    // (the local space starts at the head; the simulated head stands 1.7 m up in its own, a replayed one doesn't)
    float simPos[3], simRot[4];
    const float rel[3] = { s_xrHead.pos[0], s_xrHead.pos[1] - (XrSimulated() && !ReplayHead(simPos, simRot) ? 1.7f : 0.0f), s_xrHead.pos[2] };
    XrToGame(base, rel, off);
    for (int i = 0; i < 3; ++i)
        org[i] = vieworg[i] + off[i];
    static const float kBasis[3][3] = { { 0, 0, -1 }, { -1, 0, 0 }, { 0, 1, 0 } };
    for (int a = 0; a < 3; ++a)
    {
        float v[3];
        RotateByQuat(s_xrHead.rot, kBasis[a], v);
        const float inch[3] = { v[0] / kInchesPerMetre, v[1] / kInchesPerMetre, v[2] / kInchesPerMetre };
        XrToGame(base, inch, axis[a]);
    }
}
#endif

bool ShareEyeShadows()
{
    return s_shareShadows && s_shareShadows->current.enabled;
}

int SharedShadowView(const void *frameData, int viewIndex)
{
    static const bool s_ownSetup = [] { // BO1_VR_EYE_SHADOW_SETUP=1: the second eye sets up its own (to compare)
        const char *e = getenv("BO1_VR_EYE_SHADOW_SETUP");
        return e && *e && *e != '0';
    }();
    if (s_ownSetup || !ShareEyeShadows() || viewIndex <= 0 || viewIndex >= 4 || EyeOfView(frameData, viewIndex) != 1)
        return -1;
    for (int v = viewIndex - 1; v >= 0; --v)
        if (EyeOfView(frameData, v) == 0)
            return v;
    return -1;
}

bool RenderStereo(refdef_s *fd, int frameTime, void (*renderScene)(refdef_s *, int))
{
    ShareShadowsDvar();
    s_twoViews = false;
    StereoViews views;
    if (!fd || !GetStereoViews(fd, views))
        return false;
    s_twoViews = true;
    const unsigned halfW = fd->width / 2;
    refdef_s *const game = fd; // (the game's own: the exposure goes back to it)
#if defined(BO1Z_HAS_OPENXR)
    if (StereoMode() == 2)
    {
        // the head: the player's view turned only by its yaw (the head's own pitch and roll are the headset's), then
        // the headset's head pose in its local space (its start: the player's eyes)
        memcpy(&s_headRefdef, fd, sizeof(refdef_s));
        refdef_s &h = s_headRefdef;
        XrHeadFrame(fd->vieworg, fd->viewaxis, h.vieworg, h.viewaxis);
        fd = &h;
    }
#endif
    // a scope at the eye: its own zoomed view first (a small square in the scene target's corner), drawn on its lens
    // in each eye (rb_backend.cpp)
    if (!s_scopeDebug)
        s_scopeDebug = _Dvar_RegisterInt("vr_scopeDebug", 0, 0, 3, 0,
                                         "VR (testing): the scope's picture plain on the lens (1), and in the eye's "
                                         "corner as well (2)");
    ScopeInfo scope;
    const int scopeRes = ScopeResDvar()->current.integer;
    bool scopeOn = scopeRes >= 64 && ScopeView(scope) && scopeRes <= (int)fd->width && scopeRes <= (int)fd->height;
    if (scopeOn)
    {
        // (only near the eye, the lens toward it: aiming down it)
        const float d[3] = { scope.lens[0] - fd->vieworg[0], scope.lens[1] - fd->vieworg[1], scope.lens[2] - fd->vieworg[2] };
        const float dist = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
        const float along = d[0] * scope.axis[0][0] + d[1] * scope.axis[0][1] + d[2] * scope.axis[0][2];
        scopeOn = dist < 14.0f && along > 0.3f;
    }
    if (scopeOn)
    {
        static refdef_s s_scopeRefdef;
        memcpy(&s_scopeRefdef, fd, sizeof(refdef_s));
        refdef_s &r = s_scopeRefdef;
        r.x = r.y = 0;
        r.width = r.height = (unsigned)scopeRes;
        for (int i = 0; i < 3; ++i)
        {
            r.vieworg[i] = scope.lens[i] + scope.axis[0][i] * scope.front;
            for (int a = 0; a < 3; ++a)
                r.viewaxis[a][i] = scope.axis[a][i];
        }
        r.tanHalfFovX = r.tanHalfFovY = scope.tanHalf;
        r.fov_x = 2.0f * atanf(scope.tanHalf) * 57.29578f;
        r.dof = {};
        r.blurRadius = 0.0f;
        g_projection = { true, -scope.tanHalf, scope.tanHalf, scope.tanHalf, -scope.tanHalf };
        s_currentEye = 2;
        renderScene(&r, 0);
        s_currentEye = -1;
        g_projection.active = false;
        static unsigned s_logged;
        if (s_logged++ % 900 == 0)
            Com_Printf(0, "[vr] scope view: %d px, %.1f deg, lens radius %.2f in\n", scopeRes, r.fov_x, scope.radius);
    }
    for (int e = 0; e < 2; ++e)
    {
        memcpy(&s_eyeRefdef, fd, sizeof(refdef_s));
        refdef_s &r = s_eyeRefdef;
        // each eye is drawn as a whole view (the game's full-screen path: its post effects and filters assume it),
        // and the render thread copies it out before the next eye; the preview then puts the two side by side
        (void)halfW;
        // the eye's position: the head (the game's view) plus the eye's offset in the head's frame
        float off[3];
        XrToGame(fd->viewaxis, views.eye[e].pos, off);
        for (int i = 0; i < 3; ++i)
            r.vieworg[i] = fd->vieworg[i] + off[i];
        // the eye's rotation relative to the head (canted displays): the game's axes turned by it
        const float *q = views.eye[e].rot;
        if (fabsf(q[3]) < 0.99999f)
        {
            // OpenXR's head-frame unit vectors for the game's forward / left / up, rotated, then back to the world
            static const float kBasis[3][3] = { { 0, 0, -1 }, { -1, 0, 0 }, { 0, 1, 0 } };
            for (int a = 0; a < 3; ++a)
            {
                float v[3];
                RotateByQuat(q, kBasis[a], v);
                const float inch[3] = { v[0] / kInchesPerMetre, v[1] / kInchesPerMetre, v[2] / kInchesPerMetre };
                XrToGame(fd->viewaxis, inch, r.viewaxis[a]);
            }
        }
        const EyeFov &f = views.fov[e];
        s_lastFov[e] = f;
        s_haveFov = true;
        r.tanHalfFovX = (f.tanRight - f.tanLeft) * 0.5f;
        r.tanHalfFovY = (f.tanUp - f.tanDown) * 0.5f;
        g_projection = { true, f.tanLeft, f.tanRight, f.tanUp, f.tanDown };
        // where this eye sees the scope's lens
        s_pendingScopeOn[e] = false;
        if (scopeOn)
        {
            const float d[3] = { scope.lens[0] - r.vieworg[0], scope.lens[1] - r.vieworg[1], scope.lens[2] - r.vieworg[2] };
            const float fwd = d[0] * r.viewaxis[0][0] + d[1] * r.viewaxis[0][1] + d[2] * r.viewaxis[0][2];
            const float left = d[0] * r.viewaxis[1][0] + d[1] * r.viewaxis[1][1] + d[2] * r.viewaxis[1][2];
            const float up = d[0] * r.viewaxis[2][0] + d[1] * r.viewaxis[2][1] + d[2] * r.viewaxis[2][2];
            if (fwd > 0.5f)
            {
                ScopeOnEye &so = s_pendingScope[e];
                const float tx = -left / fwd, ty = up / fwd;
                so.u = (tx - f.tanLeft) / (f.tanRight - f.tanLeft);
                so.v = (f.tanUp - ty) / (f.tanUp - f.tanDown);
                const float dist = sqrtf(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
                const float rt = scope.radius / dist;
                so.ru = rt / (f.tanRight - f.tanLeft);
                so.rv = rt / (f.tanUp - f.tanDown);
                // the eye off the scope's axis: its direction to the lens against the scope's, in the scope's own
                // left / up (the shadow comes from the side the eye has moved to)
                const float sl = (d[0] * scope.axis[1][0] + d[1] * scope.axis[1][1] + d[2] * scope.axis[1][2]) / dist;
                const float su = (d[0] * scope.axis[2][0] + d[1] * scope.axis[2][1] + d[2] * scope.axis[2][2]) / dist;
                // (about 7 degrees off: the shadow halfway in; the scope's left is the picture's -x, its up -y)
                const float k = 1.0f / 0.25f;
                so.shadowX = -sl * k;
                so.shadowY = su * k;
                so.bright = 1.0f;
                // the gun's roll against the eye: the scope's up seen in the eye's picture (right, up)
                {
                    const float *gu = scope.axis[2];
                    const float ux = -(gu[0] * r.viewaxis[1][0] + gu[1] * r.viewaxis[1][1] + gu[2] * r.viewaxis[1][2]);
                    const float uy = gu[0] * r.viewaxis[2][0] + gu[1] * r.viewaxis[2][1] + gu[2] * r.viewaxis[2][2];
                    const float ul = sqrtf(ux * ux + uy * uy);
                    so.rotC = ul > 1e-3f ? uy / ul : 1.0f;
                    so.rotS = ul > 1e-3f ? ux / ul : 0.0f;
                }
                so.reticle = scope.reticle;
                // (an eye well off the scope's axis sees only dark glass: the model's own lens left as it is)
                s_pendingScopeOn[e] = so.shadowX * so.shadowX + so.shadowY * so.shadowY < 1.0f;
                if (ScopeDebug())
                {
                    static int s_n;
                    if (s_n++ % 120 < 2)
                        Com_Printf(0, "[vr] scope on eye %d: eye at %.1f %.1f %.1f, lens %.1f ahead %.1f left %.1f up: u %.3f v %.3f\n",
                                   e, r.vieworg[0], r.vieworg[1], r.vieworg[2], fwd, left, up, so.u, so.v);
                }
            }
        }
        s_secondEye = e == 1;
        s_currentEye = e;
        const auto sceneT0 = std::chrono::steady_clock::now();
        renderScene(&r, e == 0 ? frameTime : 0);
        {
            // the main thread's time per eye's scene (culling, sorting, the draw lists): logged every 600 frames
            static double s_sceneMs[2];
            static unsigned s_sceneN;
            s_sceneMs[e] += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - sceneT0).count();
            if (e == 1 && ++s_sceneN == 600)
            {
                Com_Printf(0, "[vr] scene setup per frame: first eye %.2f ms, second eye %.2f ms\n", s_sceneMs[0] / 600.0,
                           s_sceneMs[1] / 600.0);
                s_sceneMs[0] = s_sceneMs[1] = 0.0;
                s_sceneN = 0;
            }
        }
        s_currentEye = -1;
        s_secondEye = false;
        // the renderer keeps the eye adaptation (exposure) in the refdef from frame to frame: the first eye's goes
        // back to the game's own refdef, or the view stays at the first frame's (dark) exposure
        if (e == 0)
        {
            const size_t from = offsetof(refdef_s, oldExposureId), to = offsetof(refdef_s, exposure) + sizeof(float);
            memcpy(reinterpret_cast<char *>(game) + from, reinterpret_cast<const char *>(&r) + from, to - from);
        }
        g_projection.active = false;
    }
#if defined(BO1Z_HAS_OPENXR)
    if (StereoMode() == 2)
    {
        bo1xr::PushRenderedViews(s_xrEyes); // what the headset is told the frame was drawn from
        s_xrHave = false; // (the next frame locates afresh)
    }
#endif
    return true;
}
} // namespace bo1vr
