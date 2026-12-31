// BOZportable: World at War's images for Black Ops - its .iwd archives (zip files) and its .iwi image files.
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace waw
{
// the files of a game's .iwd archives (later archives override earlier ones, as the game reads them)
class IwdSet
{
public:
    // every iw_*.iwd in a folder, in the game's order (by name); false if none could be read
    bool AddFolder(const std::string &folder);
    bool Add(const std::string &path);
    bool Read(const std::string &name, std::vector<uint8_t> &out) const;   // a file ("images/x.iwi"), case aside
    size_t size() const { return files.size(); }

private:
    struct Entry { size_t archive; uint32_t offset, packed, size; uint16_t method; };
    std::vector<std::string> archives;
    std::map<std::string, Entry> files;   // lower-case name -> where
};

// a World at War .iwi (version 6) as a Black Ops one (version 13): the same pixels, a new header; false if it is not one
bool IwiT4ToT5(const std::vector<uint8_t> &t4, std::vector<uint8_t> &t5);
} // namespace waw
