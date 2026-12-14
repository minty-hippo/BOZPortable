// BOZportable: trimming the retail .iwd archives down to what the Zombies maps use.
//
// The retail main/ folder holds ~7 GB of .iwd archives (zip files): images, streamed sounds and localized voice lines
// for the campaign, multiplayer and Zombies. The Zombies zones name every image (GfxImage "~-gzombie_wall_c" ->
// images/~-gzombie_wall_c.iwi) and every streamed sound ("sound\amb\...\x.wav", "english\sound\vox\...\y.wav") they
// use, so an entry no Zombies fastfile names is never read. The trimmer reads the archives' central directories,
// collects the names each entry can be referred to by, inflates the fastfiles once looking for those names, and writes
// each archive again with only the named entries (their compressed data copied as is, in the original order: the same
// retail files give the same output on every machine). Configs, weapon files and anything else that isn't an image or
// a sound are always kept.
#include "bo1_iwdtrim.h"

#include <zlib/zlib.h>

#include <algorithm>
#include <cctype>
#include <cstring>
#include <fstream>
#include <unordered_map>

namespace fs = std::filesystem;

namespace bo1trim
{
namespace
{
uint16_t U16(const unsigned char *p)
{
    return (uint16_t)(p[0] | (p[1] << 8));
}
uint32_t U32(const unsigned char *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
void Put16(std::string &s, uint16_t v)
{
    s.push_back((char)(v & 0xFF));
    s.push_back((char)(v >> 8));
}
void Put32(std::string &s, uint32_t v)
{
    for (int i = 0; i < 4; ++i)
        s.push_back((char)((v >> (8 * i)) & 0xFF));
}
std::string Lower(std::string s)
{
    for (char &c : s)
        c = (char)tolower((unsigned char)c);
    return s;
}

struct Entry
{
    std::string central; // the central directory record (patched with the new offset when written)
    uint32_t localOffset = 0, compSize = 0;
    uint16_t flags = 0;
    bool media = false; // an image or sound: kept only when referenced
    bool referenced = false;
};

struct Archive
{
    std::vector<Entry> entries;
};
} // namespace

bool ScanThisFastfile(const std::string &stem)
{
    std::string s = Lower(stem);
    for (const char *prefix : { "localized_", "en_", "fr_", "ge_", "it_", "sp_", "ru_", "po_", "ja_" })
        if (s.rfind(prefix, 0) == 0)
        {
            s = s.substr(strlen(prefix));
            break;
        }
    return s != "common" && s != "common_mp";
}

struct Trimmer::Impl
{
    std::unordered_map<std::string, Archive> archives; // by path
    // every name an entry can be referred to by -> the entries (archive path, index)
    std::unordered_map<std::string, std::vector<std::pair<Archive *, uint32_t>>> names;
    bool nameLength[513] = {}; // the lengths names come in (to skip lookups no name can match)
    std::string probe;

    void AddNames(Archive *a, uint32_t index, const std::string &name)
    {
        // name: lower case, '/' separated, e.g. images/foo.iwi, sound/amb/x.wav, english/sound/vox/y.wav
        const size_t dot = name.rfind('.');
        const std::string noExt = dot == std::string::npos ? name : name.substr(0, dot);
        const size_t slash = name.find('/');
        std::vector<std::string> forms = { name, noExt };
        if (slash != std::string::npos)
        {
            forms.push_back(name.substr(slash + 1));
            forms.push_back(noExt.substr(slash + 1));
            const size_t slash2 = name.find('/', slash + 1);
            if (slash2 != std::string::npos) // a language folder: english/sound/...
                forms.push_back(noExt.substr(slash2 + 1));
        }
        const size_t last = noExt.rfind('/');
        forms.push_back(last == std::string::npos ? noExt : noExt.substr(last + 1));
        std::string back = name; // sound aliases name files with backslashes
        std::replace(back.begin(), back.end(), '/', '\\');
        forms.push_back(back);
        if (slash != std::string::npos)
            forms.push_back(back.substr(slash + 1));
        for (const std::string &f : forms)
            if (f.size() >= 3 && f.size() <= 512)
            {
                nameLength[f.size()] = true;
                auto &list = names[f];
                if (list.empty() || list.back() != std::make_pair(a, index))
                    list.emplace_back(a, index);
            }
    }

    // s: a run of printable characters ending at a 0 or other binary byte. A name ends where its 0 terminator is, but
    // the byte before it may be printable too (the last byte of a size or flags field: "jgamefonts_pc"), so every
    // tail of the run is a candidate.
    void Hit(const std::string &s)
    {
        for (size_t start = 0; start + 3 <= s.size(); ++start)
        {
            if (!nameLength[s.size() - start])
                continue;
            probe.assign(s, start, std::string::npos);
            auto it = names.find(probe);
            if (it == names.end())
                continue;
            for (auto &e : it->second)
                e.first->entries[e.second].referenced = true;
            names.erase(it); // found once is enough
        }
    }
};

Trimmer::Trimmer() : m(new Impl)
{
}
Trimmer::~Trimmer() = default;

bool Trimmer::AddArchive(const fs::path &iwd, std::string &err)
{
    std::ifstream in(iwd, std::ios::binary);
    if (!in)
    {
        err = "can't open " + iwd.string();
        return false;
    }
    in.seekg(0, std::ios::end);
    const uint64_t size = (uint64_t)in.tellg();
    const uint64_t tailSize = std::min<uint64_t>(size, 65536 + 22);
    std::vector<unsigned char> tail(tailSize);
    in.seekg((std::streamoff)(size - tailSize));
    in.read((char *)tail.data(), (std::streamsize)tailSize);
    int64_t eocd = -1;
    for (int64_t i = (int64_t)tailSize - 22; i >= 0; --i)
        if (U32(&tail[i]) == 0x06054b50)
        {
            eocd = i;
            break;
        }
    if (eocd < 0)
    {
        err = iwd.filename().string() + " is not a zip archive";
        return false;
    }
    const uint16_t count = U16(&tail[eocd + 10]);
    const uint32_t cdSize = U32(&tail[eocd + 12]), cdOffset = U32(&tail[eocd + 16]);
    std::vector<unsigned char> cd(cdSize);
    in.seekg(cdOffset);
    in.read((char *)cd.data(), cdSize);
    if (!in)
    {
        err = "can't read the directory of " + iwd.string();
        return false;
    }
    Archive &a = m->archives[iwd.string()];
    a.entries.clear();
    size_t p = 0;
    for (uint32_t i = 0; i < count; ++i)
    {
        if (p + 46 > cd.size() || U32(&cd[p]) != 0x02014b50)
        {
            err = "bad directory in " + iwd.string();
            return false;
        }
        const uint16_t n = U16(&cd[p + 28]), x = U16(&cd[p + 30]), c = U16(&cd[p + 32]);
        if (p + 46 + n + x + c > cd.size())
        {
            err = "bad directory in " + iwd.string();
            return false;
        }
        Entry e;
        e.central.assign((const char *)&cd[p], 46 + n + x + c);
        e.flags = U16(&cd[p + 8]);
        e.compSize = U32(&cd[p + 20]);
        e.localOffset = U32(&cd[p + 42]);
        std::string name = Lower(std::string((const char *)&cd[p + 46], n));
        std::replace(name.begin(), name.end(), '\\', '/');
        const bool dir = !name.empty() && name.back() == '/';
        const size_t dot = name.rfind('.');
        const std::string ext = dot == std::string::npos ? "" : name.substr(dot);
        e.media = !dir && (ext == ".iwi" || ext == ".wav");
        a.entries.push_back(std::move(e));
        if (a.entries.back().media)
            m->AddNames(&a, (uint32_t)a.entries.size() - 1, name);
        p += 46 + n + x + c;
    }
    return true;
}

bool Trimmer::ScanFastfile(const fs::path &ff, const std::function<void(uint64_t)> &progress, std::string &err)
{
    std::ifstream in(ff, std::ios::binary);
    char header[12];
    if (!in.read(header, 12) || memcmp(header, "IWff", 4) != 0)
    {
        err = ff.filename().string() + " is not a fastfile";
        return false;
    }
    z_stream zs = {};
    if (inflateInit(&zs) != Z_OK)
    {
        err = "zlib";
        return false;
    }
    std::vector<unsigned char> src(1 << 20), dst(1 << 22);
    std::string run; // the printable run being read (lower case)
    uint64_t read = 12;
    bool end = false;
    while (!end)
    {
        in.read((char *)src.data(), (std::streamsize)src.size());
        const std::streamsize got = in.gcount();
        if (got <= 0)
            break;
        read += (uint64_t)got;
        zs.next_in = src.data();
        zs.avail_in = (uInt)got;
        while (zs.avail_in > 0 && !end)
        {
            zs.next_out = dst.data();
            zs.avail_out = (uInt)dst.size();
            const int rc = inflate(&zs, Z_NO_FLUSH);
            if (rc == Z_STREAM_END)
                end = true;
            else if (rc != Z_OK && rc != Z_BUF_ERROR)
            {
                inflateEnd(&zs);
                err = ff.filename().string() + ": damaged fastfile";
                return false;
            }
            const size_t produced = dst.size() - zs.avail_out;
            for (size_t i = 0; i < produced; ++i)
            {
                const unsigned char ch = dst[i];
                if (ch >= 0x20 && ch < 0x7f)
                {
                    if (run.size() >= 512) // keep the tail: that is where a name is
                        run.erase(0, 256);
                    run.push_back((char)tolower(ch));
                }
                else
                {
                    if (run.size() >= 3)
                        m->Hit(run);
                    run.clear();
                }
            }
            if (produced == 0 && rc == Z_BUF_ERROR)
                break;
        }
        if (progress)
            progress(read);
    }
    if (run.size() >= 3)
        m->Hit(run);
    inflateEnd(&zs);
    return true;
}

bool Trimmer::Write(const fs::path &from, const fs::path &to, int &keptEntries, uint64_t &keptBytes, std::string &err)
{
    keptEntries = 0;
    keptBytes = 0;
    auto it = m->archives.find(from.string());
    if (it == m->archives.end())
    {
        err = from.string() + " was not read";
        return false;
    }
    Archive &a = it->second;
    for (const Entry &e : a.entries)
        keptEntries += (!e.media || e.referenced) ? 1 : 0;
    if (keptEntries == 0)
        return true;
    std::ifstream in(from, std::ios::binary);
    const fs::path tmp = to.string() + ".part";
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!in || !out)
    {
        err = "can't write " + tmp.string();
        return false;
    }
    std::string central;
    uint32_t offset = 0;
    std::vector<char> buf;
    uint16_t written = 0;
    for (const Entry &e : a.entries)
    {
        if (e.media && !e.referenced)
            continue;
        unsigned char lh[30];
        in.seekg(e.localOffset);
        if (!in.read((char *)lh, 30) || U32(lh) != 0x04034b50)
        {
            err = "bad entry in " + from.string();
            return false;
        }
        uint64_t len = 30ull + U16(lh + 26) + U16(lh + 28) + e.compSize;
        if (e.flags & 8) // a data descriptor follows the data (with or without its signature)
        {
            unsigned char sig[4] = {};
            in.seekg((std::streamoff)(e.localOffset + len));
            in.read((char *)sig, 4);
            len += U32(sig) == 0x08074b50 ? 16 : 12;
        }
        buf.resize((size_t)len);
        in.seekg(e.localOffset);
        if (!in.read(buf.data(), (std::streamsize)len))
        {
            err = "can't read " + from.string();
            return false;
        }
        out.write(buf.data(), (std::streamsize)len);
        std::string c = e.central;
        c[42] = (char)(offset & 0xFF);
        c[43] = (char)((offset >> 8) & 0xFF);
        c[44] = (char)((offset >> 16) & 0xFF);
        c[45] = (char)((offset >> 24) & 0xFF);
        central += c;
        offset += (uint32_t)len;
        keptBytes += len;
        ++written;
    }
    std::string eocd;
    Put32(eocd, 0x06054b50);
    Put16(eocd, 0);
    Put16(eocd, 0);
    Put16(eocd, written);
    Put16(eocd, written);
    Put32(eocd, (uint32_t)central.size());
    Put32(eocd, offset);
    Put16(eocd, 0);
    out.write(central.data(), (std::streamsize)central.size());
    out.write(eocd.data(), (std::streamsize)eocd.size());
    out.close();
    in.close(); // the source may be the file being replaced
    if (!out)
    {
        err = "can't write " + tmp.string() + " (disk full?)";
        return false;
    }
    std::error_code ec;
    fs::remove(to, ec); // a hard link to the retail file: only the link goes
    fs::rename(tmp, to, ec);
    if (ec)
    {
        err = "can't replace " + to.string() + ": " + ec.message();
        return false;
    }
    return true;
}
} // namespace bo1trim
