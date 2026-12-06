#pragma once
#include "compat.h"
#define SHGFP_TYPE_CURRENT 0
#define CSIDL_PERSONAL 5
inline long SHGetFolderPathA(HWND hwnd, int csidl, HANDLE token, uint32_t flags, char* path) {
    (void)hwnd; (void)csidl; (void)token; (void)flags;
    const char* home = getenv("HOME");
    if (path) snprintf(path, MAX_PATH, "%s", home ? home : ".");
    return 0;
}
