// BOZportable: zlib for the World at War converter - the game's own copy (src/zlib) in the game, the system's in the
// standalone tools (built without the game's include path)
#pragma once
#if __has_include(<zlib/zlib.h>)
#include <zlib/zlib.h>
#else
#include <zlib.h>
#endif
