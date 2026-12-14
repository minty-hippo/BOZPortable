// BOZportable controller extras that retail PC BO1 never had: rumble (the PC build ships every rumble script
// call as a nullsub and never drives the motors), gyro aim, a health-reactive DualSense/DS4 light bar, and
// tracking of the last-used input device so button prompts follow whatever the player is holding.
//
// The game side (cgame / client) calls these; the SDL3 backend (win32/win_sdl_gamepad.cpp) implements them.
// Platforms without the SDL pad backend get no-op versions (linux/lin_stubs.cpp).
#pragma once

enum BO1PadStyle
{
    BO1PAD_STYLE_XBOX = 0,
    BO1PAD_STYLE_PLAYSTATION = 1,
    BO1PAD_STYLE_NINTENDO = 2,
};

// One-shot rumble. low = heavy (left) motor, high = light (right) motor, both 0..1. Pulses add up and decay
// linearly over durationMs.
void BO1Pad_Pulse(float low, float high, int durationMs, int localClientNum = 0);

// Continuous rumble that holds while it is re-sent every frame (camera shake / earthquakes). 0..1.
void BO1Pad_SetShake(float amount, int localClientNum = 0);

// Light bar health feedback, once per cgame frame. healthFrac 0..1; downed = in last stand.
void BO1Pad_SetHealth(float healthFrac, bool downed, bool inGame, int localClientNum = 0);

// Gyro rotation since the last call, in degrees (yaw left-positive, pitch down-positive, matching view
// angles). Returns false (and zeros) when no gyro is available.
bool BO1Pad_TakeGyro(float *yawDeg, float *pitchDeg, int localClientNum = 0);

// Prompt device tracking. The input layer reports every real event; prompts show pad glyphs only while the
// pad is the last device used.
void BO1Pad_NoteInput(bool gamepad);
bool BO1Pad_PromptsUseGamepad();

// Which glyph family the connected pad wants.
BO1PadStyle BO1Pad_Style();
BO1PadStyle BO1Pad_StyleForClient(int localClientNum);

// Test hook: run due bo1_padscript steps (called every frame, independent of window focus).
void BO1Pad_RunScript();

// Test hook: true while bo1_padsim is feeding simulated input.
bool BO1Pad_Simulating();

// Native lobby: other controllers join with Start / leave with B while it is open. Update returns the local player
// count (player 1 included); Commit hands the joined pads to players 2..N for the match's auto-join.
void BO1Pad_LobbySetActive(bool active);
int BO1Pad_LobbyUpdate();
const char *BO1Pad_LobbySlotName(int slot);
void BO1Pad_LobbyCommit(int players);
