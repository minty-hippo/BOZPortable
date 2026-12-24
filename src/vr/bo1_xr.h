// BOZportable VR (OpenXR): see bo1_xr.cpp
#pragma once

namespace bo1xr
{
// a "vr_probe" file in the game folder, or BO1_VR_PROBE=1
bool ProbeWanted(const char *gameDir);
// what the OpenXR runtime and headset offer: to the console log and <gameDir>/vr_probe.txt
void Probe(const char *gameDir);
} // namespace bo1xr
