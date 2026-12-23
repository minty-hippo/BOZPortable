// BOZportable for Android: the launcher on a second screen while the game plays (handhelds with two screens, or a
// phone with a display attached). Java's side (BozActivity.showCompanion, CompanionPresentation) puts a surface on the
// second display and passes its touches; the launcher (launcher_main.cpp, companion mode) draws into a picture of
// its own and hands it here, which copies it to that surface.
#include <SDL3/SDL.h>
#include <SDL3/SDL_system.h>

#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <jni.h>

#include <cstring>
#include <deque>
#include <mutex>

#include "and_companion.h"

namespace
{
std::mutex g_mx;              // the surface: Java replaces it while the launcher's thread draws into it
ANativeWindow *g_win = nullptr;
int g_w = 0, g_h = 0;         // its size (pixels)
int g_bufW = 0, g_bufH = 0;   // the buffers' size set on it
std::deque<BO1And_CompanionTouch> g_touches;
} // namespace

// is there a second screen to put the launcher on (a display Android marks for presentations)
bool BO1And_CompanionAvailable()
{
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    if (!env)
        return false;
    jclass cls = env->FindClass("com/bozportable/game/BozActivity");
    if (!cls)
    {
        env->ExceptionClear();
        return false;
    }
    bool out = false;
    if (jmethodID m = env->GetStaticMethodID(cls, "hasCompanionDisplay", "()Z"))
        out = env->CallStaticBooleanMethod(cls, m);
    env->ExceptionClear();
    env->DeleteLocalRef(cls);
    return out;
}

// shows / hides the second screen's surface. From a thread Java started (SDL's main thread): FindClass there finds the
// app's classes
void BO1And_CompanionShow(bool show)
{
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    if (!env)
        return;
    jclass cls = env->FindClass("com/bozportable/game/BozActivity");
    if (!cls)
    {
        env->ExceptionClear();
        return;
    }
    if (jmethodID m = env->GetStaticMethodID(cls, "showCompanion", "(Z)V"))
        env->CallStaticVoidMethod(cls, m, (jboolean)show);
    env->ExceptionClear();
    env->DeleteLocalRef(cls);
}

bool BO1And_CompanionSize(int *w, int *h)
{
    std::lock_guard<std::mutex> lk(g_mx);
    if (!g_win || g_w <= 0 || g_h <= 0)
        return false;
    *w = g_w;
    *h = g_h;
    return true;
}

bool BO1And_CompanionPopTouch(BO1And_CompanionTouch *t)
{
    std::lock_guard<std::mutex> lk(g_mx);
    if (g_touches.empty())
        return false;
    *t = g_touches.front();
    g_touches.pop_front();
    return true;
}

// copies the launcher's picture (RGBA bytes, rows of `pitch` bytes) to the second screen
bool BO1And_CompanionPresent(const void *pixels, int pitch, int w, int h)
{
    std::lock_guard<std::mutex> lk(g_mx);
    if (!g_win)
        return false;
    if (g_bufW != w || g_bufH != h)
    {
        ANativeWindow_setBuffersGeometry(g_win, w, h, WINDOW_FORMAT_RGBA_8888);
        g_bufW = w;
        g_bufH = h;
    }
    ANativeWindow_Buffer buf;
    if (ANativeWindow_lock(g_win, &buf, nullptr) != 0)
        return false;
    const int rows = h < buf.height ? h : buf.height;
    const int cols = w < buf.width ? w : buf.width;
    for (int y = 0; y < rows; ++y)
        memcpy((uint8_t *)buf.bits + (size_t)y * buf.stride * 4, (const uint8_t *)pixels + (size_t)y * pitch, (size_t)cols * 4);
    ANativeWindow_unlockAndPost(g_win);
    return true;
}

// Java: the second screen's surface (null when it goes away), and its touches
extern "C" JNIEXPORT void JNICALL Java_com_bozportable_game_BozActivity_nativeCompanionSurface(JNIEnv *env, jclass,
                                                                                             jobject surface, jint w,
                                                                                             jint h)
{
    std::lock_guard<std::mutex> lk(g_mx);
    if (g_win)
        ANativeWindow_release(g_win);
    g_win = surface ? ANativeWindow_fromSurface(env, surface) : nullptr;
    g_w = g_win ? w : 0;
    g_h = g_win ? h : 0;
    g_bufW = g_bufH = 0;
    if (!g_win)
        g_touches.clear();
}

extern "C" JNIEXPORT void JNICALL Java_com_bozportable_game_BozActivity_nativeCompanionTouch(JNIEnv *, jclass, jint action,
                                                                                           jfloat x, jfloat y)
{
    std::lock_guard<std::mutex> lk(g_mx);
    if (g_touches.size() < 256)
        g_touches.push_back({ (int)action, x, y });
}
