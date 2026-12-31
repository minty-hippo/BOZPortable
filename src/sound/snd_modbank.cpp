// BOZportable: sound aliases a mod ships as text and WAV files instead of a sound bank. The World at War weapons the
// launcher converts from the player's own install need them: OpenAssetTools can't build a Black Ops sound bank, and
// World at War's own aliases have to be read out of its zones.
//
// mods/<mod>/sound/<anything>.aliases, one alias per line, tab separated (# starts a comment):
//   name  template  file[|file...]  volMin volMax pitchMin pitchMax distMin distMax distReverbMax loop secondary
// template: a Black Ops alias whose group, curves, priorities, limits and spatialization the new alias copies (its
// own volume, pitch, distances, looping and sound come from the line). file: a WAV under mods/<mod>/sound/ (MS-ADPCM
// or 16-bit PCM); several files make one variant each. Volume and pitch are linear (1 = unchanged); secondary is
// another alias to start with it, or -.
//
// The bank is built once (the first level after the mods are on) and added to every level's banks after the level's
// own, so a level's own alias of the same name always wins.
#include "snd.h"
#include "snd_bank.h"
#include "snd_utils.h"
#include <qcommon/common.h>
#include <universal/com_files.h>
#include <universal/com_memory.h>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

snd_alias_list_t *__cdecl SND_FindAlias(const char *name);

namespace
{
struct ModAlias
{
    std::string name, templateName, secondary;
    std::vector<std::string> files;
    float volMin = 1, volMax = 1, pitchMin = 1, pitchMax = 1;
    int distMin = 0, distMax = 0, distReverbMax = 0;
    bool loop = false;
};

SndBank *s_modBank;
bool s_modBankTried;

void *ModAlloc(size_t size)
{
    void *p = calloc(1, size); // lives for the session (the mods can't change while the game runs)
    if (!p)
        Com_Error(ERR_FATAL, "out of memory for mod sound aliases");
    return p;
}

const char *ModString(const std::string &s)
{
    char *p = (char *)ModAlloc(s.size() + 1);
    memcpy(p, s.c_str(), s.size());
    return p;
}

unsigned int Rd16(const unsigned char *p) { return p[0] | (p[1] << 8); }
unsigned int Rd32(const unsigned char *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((unsigned int)p[3] << 24); }

// a WAV as a loaded sound; null if it isn't MS-ADPCM or 16-bit PCM
LoadedSound *LoadWav(const char *path)
{
    void *buf = nullptr;
    const int len = FS_ReadFile(path, &buf);
    if (len <= 0 || !buf)
    {
        Com_PrintWarning(0, "mod sounds: missing %s\n", path);
        return nullptr;
    }
    const unsigned char *b = (const unsigned char *)buf;
    LoadedSound *out = nullptr;
    if (len >= 12 && !memcmp(b, "RIFF", 4) && !memcmp(b + 8, "WAVE", 4))
    {
        unsigned int fmtTag = 0, channels = 0, rate = 0, blockAlign = 0, bits = 0, samplesPerBlock = 0, factFrames = 0;
        const unsigned char *data = nullptr;
        unsigned int dataSize = 0;
        for (int o = 12; o + 8 <= len;)
        {
            const unsigned int size = Rd32(b + o + 4);
            const unsigned char *c = b + o + 8;
            if ((int)(o + 8 + size) > len)
                break;
            if (!memcmp(b + o, "fmt ", 4) && size >= 16)
            {
                fmtTag = Rd16(c);
                channels = Rd16(c + 2);
                rate = Rd32(c + 4);
                blockAlign = Rd16(c + 12);
                bits = Rd16(c + 14);
                if (fmtTag == 2 && size >= 20)
                    samplesPerBlock = Rd16(c + 18);
            }
            else if (!memcmp(b + o, "fact", 4) && size >= 4)
                factFrames = Rd32(c);
            else if (!memcmp(b + o, "data", 4))
            {
                data = c;
                dataSize = size;
            }
            o += 8 + size + (size & 1);
        }
        const bool pcm = fmtTag == 1 && bits == 16;
        const bool adpcm = fmtTag == 2 && blockAlign == 262 * channels;
        if (data && channels >= 1 && channels <= 2 && rate && (pcm || adpcm))
        {
            out = (LoadedSound *)ModAlloc(sizeof(LoadedSound));
            out->name = ModString(path);
            char *copy = (char *)ModAlloc(dataSize);
            memcpy(copy, data, dataSize);
            snd_asset &a = out->sound;
            a.format = pcm ? SND_ASSET_FORMAT_PCMS16 : SND_ASSET_FORMAT_MSADPCM;
            a.channel_count = channels;
            a.frame_rate = rate;
            a.block_size = blockAlign;
            a.frame_count = pcm ? dataSize / (2 * channels)
                                : factFrames ? factFrames : (dataSize / blockAlign) * (samplesPerBlock ? samplesPerBlock : 512);
            a.data_size = dataSize;
            a.data = copy;
            a.channel_flags = (snd_asset_channel)(channels == 2 ? SND_ASSET_CHANNEL_L | SND_ASSET_CHANNEL_R : SND_ASSET_CHANNEL_C);
        }
        else
            Com_PrintWarning(0, "mod sounds: %s isn't MS-ADPCM or 16-bit PCM (format %u)\n", path, fmtTag);
    }
    FS_FreeFile(buf);
    return out;
}

unsigned short U16(float v, float scale)
{
    v *= scale;
    return (unsigned short)(v < 0 ? 0 : v > 65535 ? 65535 : v);
}

void ParseFile(const char *text, std::vector<ModAlias> &out)
{
    std::string all(text);
    size_t pos = 0;
    while (pos < all.size())
    {
        size_t eol = all.find('\n', pos);
        std::string line = all.substr(pos, eol == std::string::npos ? std::string::npos : eol - pos);
        pos = eol == std::string::npos ? all.size() : eol + 1;
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        if (line.empty() || line[0] == '#')
            continue;
        std::vector<std::string> f;
        for (size_t s = 0;;)
        {
            size_t t = line.find('\t', s);
            f.push_back(line.substr(s, t == std::string::npos ? std::string::npos : t - s));
            if (t == std::string::npos)
                break;
            s = t + 1;
        }
        if (f.size() < 12)
            continue;
        ModAlias a;
        a.name = f[0];
        a.templateName = f[1];
        for (size_t s = 0;;)
        {
            size_t t = f[2].find('|', s);
            a.files.push_back(f[2].substr(s, t == std::string::npos ? std::string::npos : t - s));
            if (t == std::string::npos)
                break;
            s = t + 1;
        }
        a.volMin = (float)atof(f[3].c_str());
        a.volMax = (float)atof(f[4].c_str());
        a.pitchMin = (float)atof(f[5].c_str());
        a.pitchMax = (float)atof(f[6].c_str());
        a.distMin = atoi(f[7].c_str());
        a.distMax = atoi(f[8].c_str());
        a.distReverbMax = atoi(f[9].c_str());
        a.loop = atoi(f[10].c_str()) != 0;
        a.secondary = f[11] == "-" ? "" : f[11];
        out.push_back(a);
    }
}

SndBank *BuildModBank()
{
    std::vector<ModAlias> aliases;
    {
        int fileCount = 0;
        const char **files = FS_ListFiles("sound", (char *)"aliases", FS_LIST_ALL, &fileCount);
        for (int i = 0; files && i < fileCount; ++i)
        {
            void *buf = nullptr;
            if (FS_ReadFile(va("sound/%s", files[i]), &buf) > 0 && buf)
            {
                ParseFile((const char *)buf, aliases);
                FS_FreeFile(buf);
            }
        }
        if (files)
            FS_FreeFileList(files);
    }
    if (aliases.empty() || aliases.size() >= 0xFFFF)
    {
        if (aliases.size())
            Com_PrintWarning(0, "mod sounds: %u aliases is too many for one bank\n", (unsigned int)aliases.size());
        return nullptr;
    }

    SndBank *bank = (SndBank *)ModAlloc(sizeof(SndBank));
    bank->name = "mods";
    snd_alias_list_t *lists = (snd_alias_list_t *)ModAlloc(sizeof(snd_alias_list_t) * aliases.size());
    unsigned int made = 0, sounds = 0;
    for (const ModAlias &m : aliases)
    {
        snd_alias_list_t *tmpl = SND_FindAlias(m.templateName.c_str());
        if (!tmpl || !tmpl->head)
        {
            Com_PrintWarning(0, "mod sounds: %s: no template alias %s\n", m.name.c_str(), m.templateName.c_str());
            continue;
        }
        std::vector<snd_alias_t> variants;
        for (const std::string &file : m.files)
        {
            LoadedSound *loaded = LoadWav(va("sound/%s", file.c_str()));
            if (!loaded)
                continue;
            ++sounds;
            snd_alias_t a = *(const snd_alias_t *)tmpl->head;
            a.name = ModString(m.name);
            a.id = (unsigned int)SND_HashName(m.name.c_str());
            a.subtitle = nullptr;
            a.secondaryname = m.secondary.empty() ? nullptr : ModString(m.secondary);
            SoundFile *sf = (SoundFile *)ModAlloc(sizeof(SoundFile));
            sf->type = 1; // loaded
            sf->exists = 1;
            sf->u.loadSnd = loaded;
            a.soundFile = sf;
            a.flags = (a.flags & ~0x0000C001u) | (1u << 14) | (m.loop ? 1u : 0u); // loaded; looping per the line
            a.volMin = U16(m.volMin, 65535.0f);
            a.volMax = U16(m.volMax, 65535.0f);
            a.pitchMin = U16(m.pitchMin, 32767.0f);
            a.pitchMax = U16(m.pitchMax, 32767.0f);
            if (m.distMax > 0)
            {
                a.distMin = (unsigned short)m.distMin;
                a.distMax = (unsigned short)(m.distMax > m.distMin ? m.distMax : m.distMin);
                a.distReverbMax = (unsigned short)(m.distReverbMax > a.distMax ? m.distReverbMax : a.distMax);
            }
            a.probability = 255;
            variants.push_back(a);
        }
        if (variants.empty())
            continue;
        snd_alias_t *heads = (snd_alias_t *)ModAlloc(sizeof(snd_alias_t) * variants.size());
        memcpy(heads, variants.data(), sizeof(snd_alias_t) * variants.size());
        snd_alias_list_t &list = lists[made++];
        list.name = heads[0].name;
        list.id = heads[0].id;
        list.head = heads;
        list.count = (int)variants.size();
        list.sequence = 0;
    }
    if (!made)
        return nullptr;
    bank->aliasCount = made;
    bank->alias = lists;
    SndIndexEntry *index = (SndIndexEntry *)ModAlloc(sizeof(SndIndexEntry) * made);
    for (unsigned int i = 0; i < made; ++i)
        index[i].value = index[i].next = 0xFFFF;
    // the bank's open hash (SND_FindInIndex): slot key % count, collisions chained through free slots
    std::vector<unsigned int> overflow;
    for (unsigned int i = 0; i < made; ++i)
    {
        SndIndexEntry &slot = index[lists[i].id % made];
        if (slot.value == 0xFFFF)
            slot.value = (unsigned short)i;
        else
            overflow.push_back(i);
    }
    unsigned int free = 0;
    for (unsigned int i : overflow)
    {
        while (index[free].value != 0xFFFF)
            ++free;
        index[free].value = (unsigned short)i;
        unsigned int at = lists[i].id % made;
        while (index[at].next != 0xFFFF)
            at = index[at].next;
        index[at].next = (unsigned short)free;
    }
    bank->aliasIndex = index;
    Com_Printf(0, "mod sounds: %u aliases (%u sounds) from the mods\n", made, sounds);
    return bank;
}
} // namespace

// once per level, after the level's own banks: (re)adds the mods' bank, building it the first time
void SND_AddModAliasBank()
{
    if (!FS_ModStackActive()) // (no sound device too: the server and the no-device length notifies look aliases up)
        return;
    if (!s_modBankTried)
    {
        s_modBankTried = true;
        s_modBank = BuildModBank();
    }
    if (s_modBank)
        SND_AddBankLowPriority(s_modBank);
}
