// macOS-only bits that need Apple headers (kept out of the Windows-compat translation units).
#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>

// Holding a letter key (W to walk) opens the macOS accent picker over the game: turn press-and-hold off for this app.
void Lin_MacDisablePressAndHold()
{
    CFPreferencesSetAppValue(CFSTR("ApplePressAndHoldEnabled"), kCFBooleanFalse, kCFPreferencesCurrentApplication);
    CFPreferencesAppSynchronize(kCFPreferencesCurrentApplication);
}
#else
void Lin_MacDisablePressAndHold() {}
#endif
