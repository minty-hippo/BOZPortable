// BOZportable VR: math shared by the stereo views and the body (no engine dependencies: tools/vr_body_test.cpp)
#include "bo1_vr.h"

#include <cmath>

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

void QuatFromAxes(const float x[3], const float y[3], const float z[3], float q[4])
{
    const float m00 = x[0], m11 = y[1], m22 = z[2];
    const float tr = m00 + m11 + m22;
    if (tr > 0.0f)
    {
        const float s = sqrtf(tr + 1.0f) * 2.0f;
        q[3] = 0.25f * s;
        q[0] = (y[2] - z[1]) / s;
        q[1] = (z[0] - x[2]) / s;
        q[2] = (x[1] - y[0]) / s;
    }
    else if (m00 > m11 && m00 > m22)
    {
        const float s = sqrtf(1.0f + m00 - m11 - m22) * 2.0f;
        q[3] = (y[2] - z[1]) / s;
        q[0] = 0.25f * s;
        q[1] = (y[0] + x[1]) / s;
        q[2] = (z[0] + x[2]) / s;
    }
    else if (m11 > m22)
    {
        const float s = sqrtf(1.0f + m11 - m00 - m22) * 2.0f;
        q[3] = (z[0] - x[2]) / s;
        q[0] = (y[0] + x[1]) / s;
        q[1] = 0.25f * s;
        q[2] = (z[1] + y[2]) / s;
    }
    else
    {
        const float s = sqrtf(1.0f + m22 - m00 - m11) * 2.0f;
        q[3] = (x[1] - y[0]) / s;
        q[0] = (z[0] + x[2]) / s;
        q[1] = (z[1] + y[2]) / s;
        q[2] = 0.25f * s;
    }
    const float l = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    for (int i = 0; i < 4; ++i)
        q[i] /= l;
}
} // namespace bo1vr
