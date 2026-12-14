// BOZportable: controller-family button icons for text prompts.
//
// The retail fonts carry one set of pad glyphs (code points 1-6 and 14-25, Xbox-style). When a PlayStation or
// Nintendo pad is in use, DrawText2D asks RB_PadGlyphSubst for a replacement: a material cloned from the font's
// own material whose colour map is a small atlas generated here at first use. The icons are drawn procedurally
// (plain geometric face-button symbols and shoulder labels, white on transparent, so the text colour still tints
// them). Nothing is loaded from disk.
#include <d3d9.h>
#include <cmath>
#include <cstring>
#include <cstdint>

#include "r_material.h"
#include "r_init.h"
#include <portable/bo1_padfx.h>

void Com_Printf(int channel, const char *fmt, ...);

namespace
{
constexpr int kCell = 64;
constexpr int kCols = 8;
constexpr int kRows = 4;
constexpr int kW = kCell * kCols;
constexpr int kH = kCell * kRows;

enum Icon
{
    IC_CROSS, IC_CIRCLE, IC_SQUARE, IC_TRIANGLE, IC_L1, IC_R1, IC_L2, IC_R2, IC_L3, IC_R3, IC_OPTIONS, IC_TOUCHPAD,
    IC_N_A, IC_N_B, IC_N_X, IC_N_Y, IC_N_L, IC_N_R, IC_N_ZL, IC_N_ZR, IC_N_PLUS, IC_N_MINUS, IC_N_LS, IC_N_RS,
    IC_COUNT
};

// 5x7 bitmap letters (own design), rows top to bottom, bit 4 = leftmost column
struct Letter { char c; uint8_t rows[7]; };
constexpr Letter kLetters[] = {
    { 'A', { 0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11 } },
    { 'B', { 0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E } },
    { 'X', { 0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11 } },
    { 'Y', { 0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04 } },
    { 'L', { 0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F } },
    { 'R', { 0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11 } },
    { 'Z', { 0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F } },
    { 'S', { 0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E } },
    { '1', { 0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E } },
    { '2', { 0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F } },
    { '3', { 0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E } },
};

const uint8_t *LetterRows(char c)
{
    for (const Letter &l : kLetters)
        if (l.c == c)
            return l.rows;
    return nullptr;
}

// Is (x, y) - cell coordinates in [-1, 1], y down - inside the text 'label' laid out centred with 'scale'
// (height of a letter in cell units)?
bool InLabel(const char *label, float x, float y, float scale)
{
    const int n = static_cast<int>(strlen(label));
    const float px = scale / 7.0f;                    // one bitmap pixel
    const float advance = 6.0f * px;                  // 5 px + 1 px gap
    const float width = n * advance - px;
    const float left = -width * 0.5f;
    const float top = -scale * 0.5f;
    if (y < top || y >= top + scale || x < left || x >= left + width)
        return false;
    const int idx = static_cast<int>((x - left) / advance);
    const float lx = (x - left) - idx * advance;
    const int col = static_cast<int>(lx / px);
    const int row = static_cast<int>((y - top) / px);
    if (idx < 0 || idx >= n || col < 0 || col > 4 || row < 0 || row > 6)
        return false;
    const uint8_t *rows = LetterRows(label[idx]);
    return rows && (rows[row] >> (4 - col)) & 1;
}

float SegDist(float px, float py, float ax, float ay, float bx, float by)
{
    const float dx = bx - ax, dy = by - ay;
    float t = ((px - ax) * dx + (py - ay) * dy) / (dx * dx + dy * dy);
    t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
    const float ex = px - (ax + t * dx), ey = py - (ay + t * dy);
    return std::sqrt(ex * ex + ey * ey);
}

bool InRoundRect(float x, float y, float hw, float hh, float r)
{
    const float qx = std::fabs(x) - (hw - r), qy = std::fabs(y) - (hh - r);
    const float ox = qx > 0.0f ? qx : 0.0f, oy = qy > 0.0f ? qy : 0.0f;
    return std::sqrt(ox * ox + oy * oy) <= r && std::fabs(x) <= hw && std::fabs(y) <= hh;
}

bool InTriangle(float x, float y, float size)
{
    // equilateral, pointing up, centred
    const float h = size * 1.5f;
    const float topY = -h * 0.55f, baseY = h * 0.45f;
    if (y < topY || y > baseY)
        return false;
    const float halfW = (y - topY) / (baseY - topY) * size * 0.866f * 1.15f;
    return std::fabs(x) <= halfW;
}

// coverage of one sample: base shape minus knocked-out symbol
bool Sample(int icon, float x, float y)
{
    const float r = std::sqrt(x * x + y * y);
    const bool disk = r <= 0.94f;
    const bool pill = InRoundRect(x, y, 0.96f, 0.66f, 0.36f);
    switch (icon)
    {
    case IC_CROSS:
        return disk && !(std::fabs(x) < 0.5f && std::fabs(y) < 0.5f &&
                         (SegDist(x, y, -0.4f, -0.4f, 0.4f, 0.4f) < 0.1f || SegDist(x, y, -0.4f, 0.4f, 0.4f, -0.4f) < 0.1f));
    case IC_CIRCLE:
        return disk && !(std::fabs(r - 0.42f) < 0.1f);
    case IC_SQUARE:
    {
        const float m = std::fmax(std::fabs(x), std::fabs(y));
        return disk && !(m <= 0.44f && m >= 0.25f);
    }
    case IC_TRIANGLE:
        return disk && !(InTriangle(x, y + 0.02f, 0.55f) && !InTriangle(x, y - 0.06f, 0.33f));
    case IC_L1: return pill && !InLabel("L1", x, y, 0.62f);
    case IC_R1: return pill && !InLabel("R1", x, y, 0.62f);
    case IC_L2: return pill && !InLabel("L2", x, y, 0.62f);
    case IC_R2: return pill && !InLabel("R2", x, y, 0.62f);
    case IC_L3: return disk && !InLabel("L3", x, y, 0.62f);
    case IC_R3: return disk && !InLabel("R3", x, y, 0.62f);
    case IC_OPTIONS:
        // small pill with three bars
        return InRoundRect(x, y, 0.62f, 0.86f, 0.3f) &&
               !(std::fabs(x) < 0.36f && (std::fabs(y + 0.36f) < 0.08f || std::fabs(y) < 0.08f || std::fabs(y - 0.36f) < 0.08f));
    case IC_TOUCHPAD:
        // wide outlined panel
        return InRoundRect(x, y, 0.96f, 0.62f, 0.2f) && !InRoundRect(x, y, 0.8f, 0.46f, 0.1f);
    case IC_N_A: return disk && !InLabel("A", x, y, 0.8f);
    case IC_N_B: return disk && !InLabel("B", x, y, 0.8f);
    case IC_N_X: return disk && !InLabel("X", x, y, 0.8f);
    case IC_N_Y: return disk && !InLabel("Y", x, y, 0.8f);
    case IC_N_L: return pill && !InLabel("L", x, y, 0.66f);
    case IC_N_R: return pill && !InLabel("R", x, y, 0.66f);
    case IC_N_ZL: return pill && !InLabel("ZL", x, y, 0.62f);
    case IC_N_ZR: return pill && !InLabel("ZR", x, y, 0.62f);
    case IC_N_PLUS: return disk && !((std::fabs(x) < 0.1f && std::fabs(y) < 0.45f) || (std::fabs(y) < 0.1f && std::fabs(x) < 0.45f));
    case IC_N_MINUS: return disk && !(std::fabs(y) < 0.1f && std::fabs(x) < 0.45f);
    case IC_N_LS: return disk && !InLabel("LS", x, y, 0.62f);
    case IC_N_RS: return disk && !InLabel("RS", x, y, 0.62f);
    default: return false;
    }
}

void DrawAtlas(uint8_t *bits, int pitch)
{
    for (int icon = 0; icon < IC_COUNT; ++icon)
    {
        const int cx = (icon % kCols) * kCell, cy = (icon / kCols) * kCell;
        for (int py = 0; py < kCell; ++py)
        {
            for (int px = 0; px < kCell; ++px)
            {
                int hits = 0;
                for (int sy = 0; sy < 4; ++sy)
                    for (int sx = 0; sx < 4; ++sx)
                    {
                        const float x = ((px + (sx + 0.5f) / 4.0f) / kCell) * 2.0f - 1.0f;
                        const float y = ((py + (sy + 0.5f) / 4.0f) / kCell) * 2.0f - 1.0f;
                        hits += Sample(icon, x * 1.04f, y * 1.04f);
                    }
                uint32_t *out = reinterpret_cast<uint32_t *>(bits + (cy + py) * pitch) + cx + px;
                const uint32_t a = static_cast<uint32_t>(hits * 255 / 16);
                *out = (a << 24) | 0x00FFFFFFu;
            }
        }
    }
}

IDirect3DDevice9 *s_dev;
IDirect3DTexture9 *s_tex;
bool s_failed;
GfxImage s_image;

struct Clone { const Material *src; Material mat; MaterialTextureDef tex[8]; };
Clone s_clones[16];
int s_cloneCount;

bool EnsureTexture()
{
    if (s_dev != dx.device)
    {
        if (s_tex)
            s_tex->Release();
        s_tex = nullptr;
        s_dev = dx.device;
        s_failed = false;
        s_cloneCount = 0;
    }
    if (s_tex)
        return true;
    if (s_failed || !dx.device)
        return false;
    IDirect3DTexture9 *tex = nullptr;
    if (FAILED(dx.device->CreateTexture(kW, kH, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, &tex, nullptr)) || !tex)
    {
        s_failed = true;
        Com_Printf(8, "[padglyphs] CreateTexture failed\n");
        return false;
    }
    D3DLOCKED_RECT lr;
    if (FAILED(tex->LockRect(0, &lr, nullptr, 0)))
    {
        tex->Release();
        s_failed = true;
        return false;
    }
    DrawAtlas(static_cast<uint8_t *>(lr.pBits), lr.Pitch);
    tex->UnlockRect(0);
    std::memset(&s_image, 0, sizeof(s_image));
    s_image.texture.map = tex;
    s_image.mapType = 3; // MAPTYPE_2D
    s_image.width = kW;
    s_image.height = kH;
    s_image.depth = 1;
    s_image.levelCount = 1;
    s_image.noPicmip = true;
    s_tex = tex;
    return true;
}

const Material *CloneFor(const Material *src)
{
    for (int i = 0; i < s_cloneCount; ++i)
        if (s_clones[i].src == src)
            return &s_clones[i].mat;
    if (s_cloneCount >= 16 || !src->textureTable || !src->textureCount || src->textureCount > 8)
        return nullptr;
    Clone &c = s_clones[s_cloneCount];
    std::memcpy(&c.mat, src, sizeof(Material));
    std::memcpy(c.tex, src->textureTable.get(), sizeof(MaterialTextureDef) * src->textureCount);
    for (int t = 0; t < src->textureCount; ++t)
        c.tex[t].u.image = &s_image; // the font atlas is the only map a font material samples
    c.mat.textureTable = c.tex;
    c.src = src;
    ++s_cloneCount;
    return &c.mat;
}

int IconFor(BO1PadStyle style, unsigned letter)
{
    if (style == BO1PAD_STYLE_PLAYSTATION)
    {
        switch (letter)
        {
        case 1: return IC_CROSS;
        case 2: return IC_CIRCLE;
        case 3: return IC_SQUARE;
        case 4: return IC_TRIANGLE;
        case 5: return IC_L1;
        case 6: return IC_R1;
        case 14: return IC_OPTIONS;
        case 15: return IC_TOUCHPAD;
        case 16: return IC_L3;
        case 17: return IC_R3;
        case 18: return IC_L2;
        case 19: return IC_R2;
        default: return -1;
        }
    }
    if (style == BO1PAD_STYLE_NINTENDO)
    {
        // buttons are mapped by position, so the Xbox "A" (bottom) is Nintendo's B, and so on
        switch (letter)
        {
        case 1: return IC_N_B;
        case 2: return IC_N_A;
        case 3: return IC_N_Y;
        case 4: return IC_N_X;
        case 5: return IC_N_L;
        case 6: return IC_N_R;
        case 14: return IC_N_PLUS;
        case 15: return IC_N_MINUS;
        case 16: return IC_N_LS;
        case 17: return IC_N_RS;
        case 18: return IC_N_ZL;
        case 19: return IC_N_ZR;
        default: return -1;
        }
    }
    return -1;
}
} // namespace

// Replacement material + texture coordinates for pad glyph 'letter' drawn with font material 'fontMaterial',
// or nullptr to draw the font's own glyph. Render thread only.
const Material *RB_PadGlyphSubst(const Material *fontMaterial, unsigned letter, int localClientNum, float *s0, float *t0, float *s1, float *t1)
{
    if (!fontMaterial || letter == 0 || letter > 31)
        return nullptr;
    const int icon = IconFor(BO1Pad_StyleForClient(localClientNum), letter);
    if (icon < 0 || !EnsureTexture())
        return nullptr;
    const Material *mat = CloneFor(fontMaterial);
    if (!mat)
        return nullptr;
    const float u = static_cast<float>(icon % kCols) / kCols, v = static_cast<float>(icon / kCols) / kRows;
    const float inset = 0.5f / kW;
    *s0 = u + inset;
    *t0 = v + 0.5f / kH;
    *s1 = u + 1.0f / kCols - inset;
    *t1 = v + 1.0f / kRows - 0.5f / kH;
    return mat;
}
