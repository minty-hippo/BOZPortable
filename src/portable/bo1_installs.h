// BOZportable: other games' installs (World at War, for the waw mod's converter) in the places games install to:
// Steam's libraries, Wine bottles on a Mac, the usual install folders (bo1_firstrun.cpp)
#pragma once
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

// each <root>/<name> folder that passes check, once each
std::vector<std::filesystem::path> BO1_FindInstalls(const std::vector<std::string> &names,
                                                    const std::function<bool(const std::filesystem::path &)> &check);
