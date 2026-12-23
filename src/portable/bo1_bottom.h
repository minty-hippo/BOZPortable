#pragma once
// The second screen's keyboard (Android two-screen handhelds; launcher_main.cpp draws it). Whatever wants text says
// so every frame it does (BO1_BottomWantText), and takes what was typed there (BO1_BottomTakeKey). Elsewhere nothing
// draws the keyboard and the calls do nothing.
#include <string>

enum BO1BottomAsker
{
    BO1_BOTTOM_LAUNCHER = 1, // the launcher's name / text popup
    BO1_BOTTOM_GAME = 2,     // the game (the theater's YouTube browser)
};
// the keys sent: a printable character, or one of these
enum
{
    BO1_BOTTOMKEY_BACKSPACE = 8,
    BO1_BOTTOMKEY_ENTER = 13,
    BO1_BOTTOMKEY_PASTE = 22,
    BO1_BOTTOMKEY_CANCEL = 27,
};

void BO1_BottomWantText(int asker, const char *title, const std::string &text);
// what wants text now (asked within the last moment); false when nothing does
bool BO1_BottomTextWanted(int *asker, std::string *title, std::string *text);
// from the second screen: a key for whoever asks now
void BO1_BottomPushKey(int asker, int key);
// the next key typed for this asker (0 when none)
int BO1_BottomTakeKey(int asker);
