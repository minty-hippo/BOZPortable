#pragma once
// the launcher on a second screen during a match (Android; and_companion.cpp)
struct BO1And_CompanionTouch
{
    int action; // 0 down, 1 up, 2 move, 3 cancel (Android's MotionEvent actions)
    float x, y; // pixels on the second screen's surface
};
bool BO1And_CompanionAvailable();
void BO1And_CompanionShow(bool show);
bool BO1And_CompanionSize(int *w, int *h);
bool BO1And_CompanionPopTouch(BO1And_CompanionTouch *t);
bool BO1And_CompanionPresent(const void *pixels, int pitch, int w, int h);
