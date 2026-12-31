// BOZportable: the waw mod (World at War's zombie weapons) in the game; see waw_engine.cpp.
#pragma once

// with the waw mod on: converts its weapons from World at War's install when they aren't yet (or an older converter
// made them), then whether its zone (waw_weapons) is there to load with the level. Called by Com_LoadLevelFastFiles
// after Black Ops' common zone and before the level's mod zones.
bool WAW_LevelZone();
