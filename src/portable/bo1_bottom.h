#pragma once
// The second screen's keyboard (Android two-screen handhelds; launcher_main.cpp draws it). Whatever wants text says
// so every frame it does (BO1_BottomWantText), and takes what was typed there (BO1_BottomTakeKey). Elsewhere nothing
// draws the keyboard and the calls do nothing.
#include <string>
#include <vector>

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

// the match's players for the second screen (the game publishes them, a few times a second)
struct BO1BottomPlayer
{
    std::string name;
    int hp = -1;        // percent, -1 unknown
    int maxHp = 100;    // maximum health (more with Juggernog)
    int hit = 50;       // a zombie hit's damage: the bar's segments are the hits the player can take
    bool downed = false;
    int slot = 0;       // colour (the player's place: white, blue, yellow, green)
    bool you = false;
    std::string perks; // perk letters (BO1_BottomPerkLetter): J Q S D M P X K
};
void BO1_BottomSetTeam(const std::vector<BO1BottomPlayer> &team);
// the players, when the game published them within the last moment
bool BO1_BottomGetTeam(std::vector<BO1BottomPlayer> *team);

// a Zombies perk's HUD icon (its material name, "specialty_juggernaut_zombies") as a letter, 0 when it is not one:
// J Juggernog, Q Quick Revive, S Speed Cola, D Double Tap, M Stamin-Up, P PhD Flopper, X Deadshot, K Mule Kick
char BO1_BottomPerkLetter(const char *material);
// the device shows the players on a second screen: the main HUD leaves out what is there (the perk icons)
void BO1_BottomSetActive(bool active);
bool BO1_BottomActive();

// the Kino theater's "now playing" for the second screen's ticker (the game publishes it each frame it shows)
struct BO1BottomTheater
{
    std::string status;  // downloading / waiting text (instead of playing)
    std::string title;
    int elapsed = 0, remaining = 0;
    bool playing = false;
    std::string volume;  // "VOL 50%" / "MUTED"
    std::string queued;
};
void BO1_BottomSetTheater(const BO1BottomTheater &t);
bool BO1_BottomGetTheater(BO1BottomTheater *t);
// a perk letter's HUD icon (material name), for the second screen's badges
const char *BO1_BottomPerkMaterial(char letter);
