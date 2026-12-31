// BOZportable: World at War's images for Black Ops (waw_image.h).
#include "waw_image.h"
#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include "waw_zlib.h"

namespace waw
{
namespace
{
std::string Lower(std::string s)
{
    for (char &c : s)
        c = (char)tolower((unsigned char)c);
    std::replace(s.begin(), s.end(), '\\', '/');
    return s;
}
uint16_t U16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }
uint32_t U32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
} // namespace

bool IwdSet::AddFolder(const std::string &folder)
{
    std::vector<std::string> found;
    std::error_code ec;
    for (const auto &e : std::filesystem::directory_iterator(folder, ec))
    {
        const std::string n = Lower(e.path().filename().string());
        if (n.size() > 4 && n.compare(n.size() - 4, 4, ".iwd") == 0)
            found.push_back(e.path().string());
    }
    std::sort(found.begin(), found.end(), [](const std::string &a, const std::string &b) { return Lower(a) < Lower(b); });
    bool any = false;
    for (const std::string &f : found)
        any |= Add(f);
    return any;
}

// the zip's central directory: each file's name, where its local header is, how it is packed
bool IwdSet::Add(const std::string &path)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
        return false;
    f.seekg(0, std::ios::end);
    const std::streamoff len = f.tellg();
    if (len < 22)
        return false;
    const std::streamoff tail = len < 65557 ? len : 65557;
    std::vector<uint8_t> t((size_t)tail);
    f.seekg(len - tail);
    f.read((char *)t.data(), tail);
    size_t eocd = std::string::npos;
    for (size_t i = t.size() - 22 + 1; i-- > 0;)
        if (U32(&t[i]) == 0x06054b50)
        {
            eocd = i;
            break;
        }
    if (eocd == std::string::npos)
        return false;
    const uint16_t count = U16(&t[eocd + 10]);
    const uint32_t cdSize = U32(&t[eocd + 12]), cdOff = U32(&t[eocd + 16]);
    std::vector<uint8_t> cd(cdSize);
    f.seekg(cdOff);
    f.read((char *)cd.data(), cdSize);
    if (!f)
        return false;
    const size_t a = archives.size();
    archives.push_back(path);
    size_t p = 0;
    for (uint16_t i = 0; i < count && p + 46 <= cd.size(); ++i)
    {
        if (U32(&cd[p]) != 0x02014b50)
            break;
        const uint16_t method = U16(&cd[p + 10]), nlen = U16(&cd[p + 28]), xlen = U16(&cd[p + 30]), clen = U16(&cd[p + 32]);
        const uint32_t packed = U32(&cd[p + 20]), size = U32(&cd[p + 24]), local = U32(&cd[p + 42]);
        if (p + 46 + nlen > cd.size())
            break;
        files[Lower(std::string((const char *)&cd[p + 46], nlen))] = Entry{a, local, packed, size, method};
        p += 46 + nlen + xlen + clen;
    }
    return true;
}

bool IwdSet::Read(const std::string &name, std::vector<uint8_t> &out) const
{
    auto it = files.find(Lower(name));
    if (it == files.end())
        return false;
    const Entry &e = it->second;
    std::ifstream f(archives[e.archive], std::ios::binary);
    uint8_t lh[30];
    f.seekg(e.offset);
    f.read((char *)lh, 30);
    if (!f || U32(lh) != 0x04034b50)
        return false;
    f.seekg(e.offset + 30 + U16(lh + 26) + U16(lh + 28));
    std::vector<uint8_t> packed(e.packed);
    f.read((char *)packed.data(), e.packed);
    if (!f)
        return false;
    if (e.method == 0)
    {
        out.swap(packed);
        return true;
    }
    if (e.method != 8)
        return false;
    out.assign(e.size, 0);
    z_stream zs{};
    if (inflateInit2(&zs, -MAX_WBITS) != Z_OK)
        return false;
    zs.next_in = packed.data();
    zs.avail_in = (uInt)packed.size();
    zs.next_out = out.data();
    zs.avail_out = (uInt)out.size();
    const int r = inflate(&zs, Z_FINISH);
    inflateEnd(&zs);
    return r == Z_STREAM_END && zs.total_out == e.size;
}

// World at War: "IWi", version 6, format, flags, width/height/depth (16-bit), the file's size without 0..3 of its
// largest mips (28 bytes). Black Ops: "IWi", 13, format, flags, the sizes, a gamma, and eight such sizes (48 bytes). The
// mips follow, smallest first, the same in both.
bool IwiT4ToT5(const std::vector<uint8_t> &a, std::vector<uint8_t> &b)
{
    if (a.size() < 28 || memcmp(a.data(), "IWi", 3) || a[3] != 6)
        return false;
    const uint8_t format = a[4], flags = a[5];
    const int w = U16(&a[6]), h = U16(&a[8]), d = U16(&a[10]);
    // each mip's bytes, largest first
    auto mipBytes = [&](int lw, int lh, int ld) -> uint32_t {
        switch (format)
        {
        case 11: return (uint32_t)(std::max(1, (lw + 3) / 4) * std::max(1, (lh + 3) / 4) * 8) * ld;
        case 12: case 13: return (uint32_t)(std::max(1, (lw + 3) / 4) * std::max(1, (lh + 3) / 4) * 16) * ld;
        case 1: return (uint32_t)(lw * lh * ld * 4);
        case 2: return (uint32_t)(lw * lh * ld * 3);
        case 3: return (uint32_t)(lw * lh * ld * 2);
        case 4: case 5: return (uint32_t)(lw * lh * ld);
        default: return 0;
        }
    };
    const bool cube = (flags & 4) != 0, noMips = (flags & 2) != 0;
    std::vector<uint32_t> mips;
    for (int lw = w, lh = h, ld = d;; lw = std::max(1, lw / 2), lh = std::max(1, lh / 2), ld = std::max(1, ld / 2))
    {
        mips.push_back(mipBytes(lw, lh, ld) * (cube ? 6 : 1));
        if (noMips || (lw == 1 && lh == 1 && ld == 1))
            break;
    }
    uint32_t total = 0;
    for (uint32_t m : mips)
        total += m;
    if (!mips[0] || total + 28 != a.size())
        return false;   // a format or layout this does not know: leave it
    b.assign(48, 0);
    memcpy(b.data(), "IWi", 3);
    b[3] = 13;
    b[4] = format;
    b[5] = flags & 0x0E;   // no mips, cube, volume (World at War's no-picmip and clamp bits go: Black Ops clamps in the material)
    memcpy(&b[6], &a[6], 6);
    for (int i = 0; i < 8; ++i)
    {
        if ((size_t)i >= mips.size())
            break;   // past its last mip: the rest stay 0
        uint32_t s = 48;
        for (size_t k = (size_t)i; k < mips.size(); ++k)
            s += mips[k];
        memcpy(&b[16 + 4 * i], &s, 4);
    }
    b.insert(b.end(), a.begin() + 28, a.end());
    return true;
}
} // namespace waw
