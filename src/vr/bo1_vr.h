// BOZportable VR: the stereo views and the projection a VR eye needs (bo1_vr.cpp).
//
// The game's camera (refdef) stays the player's view: in VR it is where the head is, and each eye is drawn from it with
// the eye's offset and rotation (relative to the head) and the eye's own, asymmetric field of view. Without a headset,
// vr_preview 1 draws both eyes side by side in the game's window, with a simulated pair of eyes, so the stereo path can
// be tested on a PC or handheld.
#pragma once

#include <vector>

struct playerState_s;

struct refdef_s;
struct cpose_t;
struct DObj;

struct WeaponDef;
namespace bo1vr
{
// the tangents of an eye's field of view, OpenXR's sense: left and down negative
struct EyeFov
{
    float tanLeft, tanRight, tanUp, tanDown;
};

// a pose in OpenXR's frame: metres; x right, y up, -z forward; rotation as a unit quaternion (x, y, z, w)
struct Pose
{
    float pos[3];
    float rot[4];
};

struct StereoViews
{
    Pose eye[2];      // relative to the head
    EyeFov fov[2];
    int width, height; // per eye, pixels (0: half of the game's view each)
};

// 0: one view (flat); 1: side by side preview in the window (vr_preview 1); 2: the headset's (once OpenXR drives it)
int StereoMode();
// a perk bottle's sounds (its notetracks: the cap, the gulp, the burp) held back until its soda is drunk by hand; true:
// held (not to be played now)
bool HoldDrinkSounds(unsigned weapIndex, const ::WeaponDef *weapDef, const char *noteName);
// the game's gun's muzzle in the world (the headset's hands): its shots' sound placed there
bool GunMuzzle(float out[3]);
// the guns' spread in the headset, a share of their aimed spread (vr_spread)
float GunSpreadScale();
// a VR player's shot: from the gun's muzzle along its barrel (the world), when shooting from the muzzle
bool GunRay(int clientNum, float start[3], float dir[3]);
bool GunLogOn(); // (testing: vr_gunLog)
void DamageFrom(int localClientNum, int yawByte, int pitchByte, int damage); // (a hit taken: its direction drawn)
// the renderer's skinning (gfx_d3d/r_model_skin.cpp): a bone of the headset's arms narrowed about its arm's line (the
// upper arm tapering to its cut edge): where the line passes (less the view offset), its direction, how narrow
// (the renderer, after skinning the headset's arms: their vertices' alpha the fade toward the cut edge; and whether a
// surface is theirs, drawn faded)
void ArmFadeVerts(const void *surface, void *verts, unsigned count, const float viewOffset[3]);
bool IsArmSurface(const void *surface);
bool ArmTaper(const void *boneMat, int bone, const float viewOffset[3], float point[3], float axis[3], float *scale);
// the guns reloaded by hand only (the headset with hands, the local player): the game starts no reload of its own
bool ManualReloads(int clientNum);
// a grenade thrown by hand (the local headset player): the game's wind-up before the throw skipped (it leaves the hand
// when the hand lets go)
bool HandThrows(int clientNum);
// a scope in front of the eye (the gun in hand has one): its lens's centre (world), the scope's axes (forward, left, up),
// the lens's radius and how far ahead its front is (inches), its view's half-angle's tangent
struct ScopeInfo
{
    float lens[3];
    float axis[3][3];
    float radius;
    float front;
    float tanHalf;
    bool reticle;
};
bool ScopeView(ScopeInfo &out);
// where an eye sees the lens (0..1 of its picture), its radius (of the width, of the height), the picture's brightness and
// the eye box's shadow offset (of the radius)
struct ScopeOnEye
{
    float u, v, ru, rv, bright, shadowX, shadowY;
    float rotC, rotS; // (the scope's picture turned: the gun's roll against the eye)
    bool reticle;
};
bool ScopeForEye(const void *frameData, int eye, ScopeOnEye &out);
int ScopeDebug(); // (testing: vr_scopeDebug)
int PerkDrinkState(const ::playerState_s *ps); // (the game's perk drink: 0 none, 1 held for the bottle in hand, 2 hurried)

// the eyes this frame: the headset's, or the preview's (vr_previewIpd millimetres apart, a headset-like field of view)
bool GetStereoViews(const refdef_s *fd, StereoViews &out);

// CL_RenderScene: draws the 3D view once per eye when stereo is on (false: draw it as usual)
bool RenderStereo(refdef_s *fd, int frameTime, void (*renderScene)(refdef_s *, int));

// while an eye is drawn: its asymmetric frustum, used by R_SetupProjection
struct ProjectionOverride
{
    bool active;
    float tanLeft, tanRight, tanUp, tanDown;
};
extern ProjectionOverride g_projection;

// two views a frame: the effects that reuse last frame's work per view (the sun shadow's far partition every other
// frame) must not take one eye's work for the other
bool TwoViewsPerFrame();
// the second eye of a stereo frame is being drawn (the engine's own forStereoRightEyeView: once-a-frame work skipped)
bool RenderingSecondEye();

// the frame's views that are eyes: noted as the renderer makes each view (eye -1: not an eye), read back by the
// render thread, which copies each eye's finished picture out before the next eye draws over it
void NoteView(const void *frameData, int viewIndex);
int EyeOfView(const void *frameData, int viewIndex);
// the render thread: the eye of the view it is drawing now (-1: not an eye)
void SetBackendEye(int eye);
// the second eye drawn with the first's shadow maps (vr_shareShadows), not drawing its own
bool ShareEyeShadows();
// the view (this frame, < 4) whose shadow maps the second eye's view viewIndex will be drawn with: the first eye's,
// when the eyes share shadows; -1 otherwise (the view does its own)
int SharedShadowView(const void *frameData, int viewIndex);
int BackendEye();

// foveated rendering for the view being drawn (eye -1: the flat view): the focus (0..1 of the view, from the top left)
// and the full-rate / half-rate radii (fractions of the view's height). false: off (r_foveation 0, or no rate images)
bool FoveationFor(int eye, float &cx, float &cy, float &inner, float &outer);
// eye tracking (OpenXR's eye gaze, later): where an eye looks, as tangents (x right, y up) from its view's centre
void SetGaze(bool valid, float tanX, float tanY);

// the body and hands (bo1_vr_game.cpp): one frame of the holsters and gestures (their commands go to the game); false
// without hands (no headset, no vr_previewHands)
bool BodyFrame(int localClientNum, float dt);
// the gun's place this frame, from the gun hand: the game's gun model's origin and axes
// hide: the gun in use is in no hand (holstered or dropped): the game's gun model isn't drawn
bool WeaponPlacement(const float viewOrigin[3], const float (*viewAxis)[3], float origin[3], float axis[3][3], bool *hide);
// shots go where the gun in use points (vr_aimFromGun): the user command's angles from the head's (the client's view
// angles), and the view (the head) back from the player's angles. false: as the game does it
bool GunAimAngles(const float head[3], float out[3]);
bool HeadFromAim(float angles[3]);
// the game's gun model's moving parts (the slide / bolt / pump) where the other hand holds them
void UpdateViewModelBones(DObj *obj);
// the hands' bone changes, as the engine works out a skeleton (cgame_mp/cg_pose_mp.cpp): true for the hands' own objects
bool DoControllers(const cpose_t *pose, const DObj *obj, int *partBits);
// the hands are in use (tracked or simulated): the guns are held by them, not by the game's view model alone
bool HandsActive();
// the view model's left arm hidden (its hand model is the first model: the left hand is drawn on its own)
void HideViewModelArm(DObj *obj, unsigned *partBits);
// the guns' labels for the HUD (cgame_mp/cg_vrhud.cpp): each gun held, its name and rounds, above it in the world
struct HudLabel
{
    float pos[3];
    char name[64];
    char ammo[48];
    char step[64]; // what the gun needs next to fire, by hand (empty: ready)
    bool low;
    bool shown; // name and ammo shown (inspected), else only the step
};
void HudLabels(int localClientNum, std::vector<HudLabel> &out);
// the headset's HUD, drawn in the world in each eye (gfx_d3d/rb_debug.cpp RB_DrawVrUi): text on a plane (right / up:
// the per-pixel steps, world inches) and lines; built each frame on the game's thread, taken by the render thread
struct VrUiText
{
    float pos[3], right[3], up[3];
    float color[4];
    char text[40];
};
struct VrUiLine
{
    float a[3], b[3];
    float color[4];
};
void VrUiTake(std::vector<VrUiText> &texts, std::vector<VrUiLine> &lines);

// the HUD in the world instead of on the screen: the guns' labels, the left forearm's, crosshairs where the guns point
// (vr_staticHud 0); the game's own HUD then left out (cgame_mp/cg_draw_mp.cpp)
bool DiegeticHud();
// where each gun held points: the first thing along its barrel (world)
struct AimPoint
{
    float pos[3];
    int hand;
    bool ready; // a round chambered
};
void AimPoints(int localClientNum, std::vector<AimPoint> &out);
// the left forearm raised and turned to the eyes: its panel's centre and axes (world inches, each ~1 in long)
bool ForearmPanel(int localClientNum, float pos[3], float right[3], float up[3]);
// a point in the world on the screen as an eye sees it (0..1 across the eye's half / the screen, from the top left;
// outside 0..1 when out of view); false behind the eye
bool ProjectForEye(const refdef_s *fd, int eye, const float world[3], float &u, float &v);
// the renderer (each view): the things in the world (dropped, flying to a hand) and held (but the gun in use)
void AddPropDrawSurfs();

// the headset (StereoMode 2): this frame's head and eyes located (once a frame; force: again); the head, in the
// headset's local space
bool XrUpdate(bool force);
bool XrHead(Pose &head);
// testing (vr_xrSim): the head and the controllers simulated in the headset's mode
bool XrSimulated();
// the player whose shots are as accurate as the gun aimed down its sights (the headset's: the gun in the hand aims)
bool GunAccurate(int clientNum);
float XrSimPitch();
void XrSimLook(float &yaw, float &side); // (testing: the simulated head turned and moved aside)
// testing: a recorded head pose being played back in vr_xrSim (vr_replay)
bool ReplayHead(float pos[3], float rot[4]);
// the head as the headset draws it: the game's view (vieworg, viewaxis) turned by the body's yaw, then the headset's pose
void XrHeadFrame(const float vieworg[3], const float (*viewaxis)[3], float org[3], float (*axis)[3]);
// the body's facing (the player's turning, degrees): the headset's local space turned by it into the world
void SetBodyYaw(float yaw, float deltaYaw);
float BodyYaw();
float DeltaYaw(); // the server's offset from the client's angles to the world's (delta_angles)
// the headset: the client's turning (the right stick) before its angles go out, then its walking (the left stick),
// relative to where the head looks, in the frame of the user command's yaw (cl_input_mp.cpp)
void XrTurn(float viewangles[3], float deltaYaw);
void XrMove(float cmdYaw, char &forward, char &right);
// the head's angles in the world (the body's yaw, then the headset's head)
bool XrHeadWorldAngles(float out[3], bool world);

// math, shared with the body / weapon code (and tested by tools/vr_math_test.cpp)
void RotateByQuat(const float q[4], const float v[3], float out[3]);
// a vector in OpenXR's head frame (metres) to the game's world (inches), given the game's view axes
// (axis[0] forward, axis[1] left, axis[2] up)
void XrToGame(const float (*axis)[3], const float xr[3], float out[3]);
// a rotation from its frame's axes (x right, y up, z back), as a unit quaternion
void QuatFromAxes(const float x[3], const float y[3], const float z[3], float q[4]);
} // namespace bo1vr
