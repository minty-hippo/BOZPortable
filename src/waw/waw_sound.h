// BOZportable: World at War's sound aliases as the port's mod sound aliases (src/sound/snd_modbank.cpp): an .aliases
// text file and the WAV files it names, read out of the player's World at War zones.
#pragma once
#include "t4_reader.h"
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace waw
{
class Sounds
{
public:
    // the World at War zones to take aliases from, searched in order (the first zone's alias of a name wins)
    void AddSource(const t4::Zone *z);
    // an alias the converted assets name (a weapon's sound, a notetrack): kept if World at War has it, with its
    // secondary alias; false if it has none by this name
    bool Want(const std::string &alias);

    // the .aliases file (snd_modbank.cpp's format); files are named under the mod's sound folder
    std::string AliasesText() const;
    struct File
    {
        std::string path;        // under mods/<mod>/sound/ ("waw/sfx/weapon/.../x.wav")
        const uint8_t *data;     // the WAV file, as World at War's zone holds it
        size_t size;
    };
    std::vector<File> files;
    std::vector<std::string> notes;   // what could not be converted, and why
    size_t Count() const { return aliases.size(); }

private:
    struct Alias
    {
        std::string name, templateName, secondary;
        std::vector<std::string> files;
        float volMin = 1, volMax = 1, pitchMin = 1, pitchMax = 1;
        int distMin = 0, distMax = 0, distReverbMax = 0;
        bool loop = false;
    };
    struct Found { const t4::Zone *z; const t4::Node *n; };
    Found Find(const std::string &lowName);
    std::string FileOf(const t4::Zone &z, const t4::Node &alias);

    std::vector<const t4::Zone *> sources;
    std::map<std::string, Found> index;          // lower-case alias name -> its list (built on first use)
    bool indexed = false;
    std::vector<Alias> aliases;
    std::set<std::string> done;                  // lower-case names asked for
    std::map<std::string, size_t> fileIndex;     // path -> index in files
};
} // namespace waw
