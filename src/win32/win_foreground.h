// Bring a window to the front on Windows. SetFocus / SDL_RaiseWindow only work for the process Windows already lets
// take the foreground; a launcher started from Explorer before its window existed, or a game started by the launcher,
// stayed behind other windows (the taskbar button flashed instead). Attaching to the current foreground thread's
// input for the call is the documented way a process is allowed to change the foreground window.
#pragma once
#ifdef _WIN32
#include <windows.h>

inline void Win_BringToForeground(HWND hwnd)
{
    if (!hwnd || !IsWindow(hwnd))
        return;
    if (IsIconic(hwnd))
        ShowWindow(hwnd, SW_RESTORE);
    else
        ShowWindow(hwnd, SW_SHOW);
    const HWND fg = GetForegroundWindow();
    if (fg == hwnd)
        return;
    const DWORD me = GetCurrentThreadId();
    const DWORD fgThread = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
    const bool attached = fgThread && fgThread != me && AttachThreadInput(me, fgThread, TRUE);
    BringWindowToTop(hwnd);
    SetForegroundWindow(hwnd);
    SetActiveWindow(hwnd);
    SetFocus(hwnd);
    if (attached)
        AttachThreadInput(me, fgThread, FALSE);
}
#endif
