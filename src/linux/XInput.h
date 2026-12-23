#pragma once
// One set of XInput types on POSIX: posixshim/xinput.h (the pad code reaches SDL3 through BO1_XInput*). On a
// case-insensitive disk (Windows drives, default macOS) "XInput.h" already found that file; on a case-sensitive one
// (Linux, Android) this file was a second, clashing copy of the same structs.
#include "posixshim/xinput.h"
