// BOZportable for Android: the few things the shared POSIX code (src/linux) needs that Android does differently.
//
// - The game folder: <shared storage>/BOZportable when the app has "All files access" and that folder holds the game
//   files, else the app's own folder on shared storage (Android/data/com.bozportable.game/files, which a PC can copy
//   into over USB without any permission). The player puts main/ and zone/ there.
// - Direct3DCreate9: the Direct3D 9 the engine talks to is the game's own on Vulkan (src/vulkan); DXVK, which provides
//   this on Linux, is not part of the Android build. The Vulkan renderer asks it only for adapter details and does
//   without them.
// - backtrace(): bionic has it only from Android 13; the crash and hang reports use the unwinder instead.
#include <SDL3/SDL.h>
#include <SDL3/SDL_system.h>

#include <jni.h>
#include <unwind.h>
#include <sys/stat.h>
#include <unistd.h>

#include <string>

#include "d3d9.h"

namespace
{
std::string CallStaticString(const char *method)
{
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    if (!env)
        return {};
    jclass cls = env->FindClass("com/bozportable/game/BozActivity");
    if (!cls)
    {
        env->ExceptionClear();
        return {};
    }
    std::string out;
    if (jmethodID m = env->GetStaticMethodID(cls, method, "()Ljava/lang/String;"))
    {
        if (jstring s = (jstring)env->CallStaticObjectMethod(cls, m))
        {
            const char *c = env->GetStringUTFChars(s, nullptr);
            out = c ? c : "";
            env->ReleaseStringUTFChars(s, c);
            env->DeleteLocalRef(s);
        }
    }
    env->ExceptionClear();
    env->DeleteLocalRef(cls);
    return out;
}

bool CallStaticBool(const char *method)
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
    if (jmethodID m = env->GetStaticMethodID(cls, method, "()Z"))
        out = env->CallStaticBooleanMethod(cls, m);
    env->ExceptionClear();
    env->DeleteLocalRef(cls);
    return out;
}

bool HasGameFiles(const std::string &dir)
{
    struct stat st{};
    return stat((dir + "/main").c_str(), &st) == 0 && S_ISDIR(st.st_mode) && stat((dir + "/zone").c_str(), &st) == 0;
}
} // namespace

// the game folder (see the top of this file); made if missing
std::string BO1And_GameDir()
{
    if (CallStaticBool("hasAllFilesAccess"))
    {
        const std::string shared = CallStaticString("sharedStoragePath");
        if (!shared.empty() && HasGameFiles(shared + "/BOZportable"))
            return shared + "/BOZportable";
    }
    const char *own = SDL_GetAndroidExternalStoragePath(); // Android/data/<package>/files, made by SDL
    if (own && own[0])
        return own;
    const char *internal = SDL_GetAndroidInternalStoragePath();
    return internal ? internal : ".";
}

bool BO1And_HasGameFiles(const std::string &dir)
{
    return HasGameFiles(dir);
}

// opens Android's "All files access" page for the app (to use <shared storage>/BOZportable)
void BO1And_RequestAllFilesAccess()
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
    if (jmethodID m = env->GetStaticMethodID(cls, "requestAllFilesAccess", "()V"))
        env->CallStaticVoidMethod(cls, m);
    env->ExceptionClear();
    env->DeleteLocalRef(cls);
}

// the device's vibration motor (BozActivity.vibrate): amplitude 1-255 for ms; 0 stops it. Only sent when it changes
void BO1And_Vibrate(int amplitude, int ms)
{
    static int s_lastAmp = -1;
    static Uint64 s_lastMs;
    const Uint64 now = SDL_GetTicks();
    if (amplitude == s_lastAmp && (amplitude == 0 || now - s_lastMs < 200))
        return;
    s_lastAmp = amplitude;
    s_lastMs = now;
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    if (!env)
        return;
    jclass cls = env->FindClass("com/bozportable/game/BozActivity");
    if (!cls)
    {
        env->ExceptionClear();
        return;
    }
    if (jmethodID m = env->GetStaticMethodID(cls, "vibrate", "(II)V"))
        env->CallStaticVoidMethod(cls, m, (jint)amplitude, (jint)ms);
    env->ExceptionClear();
    env->DeleteLocalRef(cls);
}

// back to the launcher after a match: BozActivity.restartToLauncher starts the app again in a new process (the game
// runs once per process); the caller ends this one
bool BO1And_RestartToLauncher()
{
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    if (!env)
        return false;
    // the activity's own class: FindClass sees only system classes on a thread Java did not start
    jobject act = (jobject)SDL_GetAndroidActivity();
    jclass cls = act ? env->GetObjectClass(act) : nullptr;
    if (act)
        env->DeleteLocalRef(act);
    if (!cls)
    {
        env->ExceptionClear();
        return false;
    }
    bool ok = false;
    if (jmethodID m = env->GetStaticMethodID(cls, "restartToLauncher", "()V"))
    {
        env->CallStaticVoidMethod(cls, m);
        ok = !env->ExceptionCheck();
    }
    env->ExceptionClear();
    env->DeleteLocalRef(cls);
    return ok;
}

extern "C" IDirect3D9 *WINAPI Direct3DCreate9(UINT)
{
    return nullptr;
}

extern "C" HRESULT WINAPI Direct3DCreate9Ex(UINT, IDirect3D9Ex **out)
{
    if (out)
        *out = nullptr;
    return E_FAIL;
}

// the PIX event markers the engine sets (DXVK provides them elsewhere): nothing to mark here
extern "C" int WINAPI D3DPERF_BeginEvent(D3DCOLOR, LPCWSTR)
{
    return 0;
}

extern "C" int WINAPI D3DPERF_EndEvent()
{
    return 0;
}

// backtrace() for the crash / hang reports (bionic's own arrives with API 33)
namespace
{
struct UnwindState
{
    void **frames;
    int max, count;
};
_Unwind_Reason_Code UnwindOne(struct _Unwind_Context *ctx, void *arg)
{
    UnwindState *s = static_cast<UnwindState *>(arg);
    const uintptr_t pc = _Unwind_GetIP(ctx);
    if (pc)
    {
        if (s->count >= s->max)
            return _URC_END_OF_STACK;
        s->frames[s->count++] = reinterpret_cast<void *>(pc);
    }
    return _URC_NO_REASON;
}
} // namespace

int BO1And_Backtrace(void **frames, int max)
{
    UnwindState s{ frames, max, 0 };
    _Unwind_Backtrace(UnwindOne, &s);
    return s.count;
}
