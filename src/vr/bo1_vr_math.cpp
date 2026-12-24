// BOZportable VR: math shared by the stereo views and the body (no engine dependencies: tools/vr_body_test.cpp)
#include "bo1_vr.h"

namespace bo1vr
{
namespace
{
const float kInchesPerMetre = 39.3701f;
}

void RotateByQuat(const float q[4], const float v[3], float out[3])
{
    // v' = v + 2w (q x v) + 2 q x (q x v)
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    const float tx = 2.0f * (y * v[2] - z * v[1]);
    const float ty = 2.0f * (z * v[0] - x * v[2]);
    const float tz = 2.0f * (x * v[1] - y * v[0]);
    out[0] = v[0] + w * tx + (y * tz - z * ty);
    out[1] = v[1] + w * ty + (z * tx - x * tz);
    out[2] = v[2] + w * tz + (x * ty - y * tx);
}

void XrToGame(const float (*axis)[3], const float xr[3], float out[3])
{
    // OpenXR: x right, y up, -z forward. The game: axis[0] forward, axis[1] left, axis[2] up
    const float fwd = -xr[2] * kInchesPerMetre, left = -xr[0] * kInchesPerMetre, up = xr[1] * kInchesPerMetre;
    for (int i = 0; i < 3; ++i)
        out[i] = axis[0][i] * fwd + axis[1][i] * left + axis[2][i] * up;
}
} // namespace bo1vr
