#pragma once
#include "compat.h"
#define SHGFP_TYPE_CURRENT 0
#define CSIDL_PERSONAL 5
inline long SHGetFolderPathA(HWND hwnd, int csidl, HANDLE token, uint32_t flags, char* path) {
    (void)hwnd; (void)csidl; (void)token; (void)flags;
    // Windows writes at most 260 bytes (its MAX_PATH), and callers size their buffers for that; here MAX_PATH is
    // PATH_MAX (4096), which overflowed FS_GetOsFolderPath's 1028 (Android's FORTIFY stopped the game at start-up)
    const char* home = getenv("HOME");
    if (!home || !*home)
        home = getenv("BO1_GAME_DIR"); // Android has no HOME
    if (path) snprintf(path, 260, "%s", home && *home ? home : ".");
    return 0;
}
