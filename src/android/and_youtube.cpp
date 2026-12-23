// BOZportable for Android: the theater's YouTube through Java (YouTube.java, NewPipeExtractor), since yt-dlp cannot
// run on Android. Called from the game's worker threads: the class is found through the activity's class loader
// (FindClass on a thread the game started sees only the system's classes).
#include <SDL3/SDL.h>
#include <SDL3/SDL_system.h>

#include <jni.h>

#include <string>

namespace
{
jclass YouTubeClass(JNIEnv *env)
{
    jobject activity = (jobject)SDL_GetAndroidActivity();
    if (!activity)
        return nullptr;
    jclass actCls = env->GetObjectClass(activity);
    jmethodID getLoader = env->GetMethodID(actCls, "getClassLoader", "()Ljava/lang/ClassLoader;");
    jobject loader = getLoader ? env->CallObjectMethod(activity, getLoader) : nullptr;
    jclass out = nullptr;
    if (loader)
    {
        jclass loaderCls = env->FindClass("java/lang/ClassLoader");
        jmethodID load = env->GetMethodID(loaderCls, "loadClass", "(Ljava/lang/String;)Ljava/lang/Class;");
        jstring name = env->NewStringUTF("com.bozportable.game.YouTube");
        out = (jclass)env->CallObjectMethod(loader, load, name);
        env->DeleteLocalRef(name);
        env->DeleteLocalRef(loaderCls);
        env->DeleteLocalRef(loader);
    }
    env->DeleteLocalRef(actCls);
    env->DeleteLocalRef(activity);
    if (env->ExceptionCheck())
    {
        env->ExceptionClear();
        return nullptr;
    }
    return out;
}

// a static String method of YouTube with String / int arguments; ok=false when it returned null or failed
template <typename... A>
std::string CallString(const char *method, const char *sig, bool *ok, A... args)
{
    *ok = false;
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    if (!env)
        return {};
    jclass cls = YouTubeClass(env);
    if (!cls)
        return {};
    std::string out;
    if (jmethodID m = env->GetStaticMethodID(cls, method, sig))
    {
        jstring r = (jstring)env->CallStaticObjectMethod(cls, m, args...);
        if (!env->ExceptionCheck() && r)
        {
            const char *c = env->GetStringUTFChars(r, nullptr);
            out = c ? c : "";
            env->ReleaseStringUTFChars(r, c);
            *ok = true;
        }
        if (r)
            env->DeleteLocalRef(r);
    }
    env->ExceptionClear();
    env->DeleteLocalRef(cls);
    return out;
}

struct JStr
{
    JNIEnv *env;
    jstring s;
    JStr(const std::string &v) : env((JNIEnv *)SDL_GetAndroidJNIEnv()), s(env ? env->NewStringUTF(v.c_str()) : nullptr) {}
    ~JStr()
    {
        if (env && s)
            env->DeleteLocalRef(s);
    }
};
} // namespace

// "id|||seconds|||channel|||title" lines (as yt-dlp's --print gave them)
std::string BO1And_YtSearch(const std::string &query, int max, bool *ok)
{
    JStr q(query);
    return CallString("search", "(Ljava/lang/String;I)Ljava/lang/String;", ok, q.s, (jint)max);
}

// "seconds\ntitle"
std::string BO1And_YtProbe(const std::string &url, bool *ok)
{
    JStr u(url);
    return CallString("probe", "(Ljava/lang/String;)Ljava/lang/String;", ok, u.s);
}

// "FILE\n<path>" or "SPLIT\n<video>\n<audio>"
std::string BO1And_YtDownload(const std::string &url, const std::string &outPath, const std::string &tmpDir, bool *ok)
{
    JStr u(url), o(outPath), t(tmpDir);
    return CallString("download", "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)Ljava/lang/String;", ok, u.s,
                      o.s, t.s);
}

bool BO1And_YtFetch(const std::string &url, const std::string &path)
{
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    if (!env)
        return false;
    jclass cls = YouTubeClass(env);
    if (!cls)
        return false;
    bool out = false;
    JStr u(url), p(path);
    if (jmethodID m = env->GetStaticMethodID(cls, "fetch", "(Ljava/lang/String;Ljava/lang/String;)Z"))
        out = env->CallStaticBooleanMethod(cls, m, u.s, p.s);
    env->ExceptionClear();
    env->DeleteLocalRef(cls);
    return out;
}

void BO1And_YtCancel()
{
    JNIEnv *env = (JNIEnv *)SDL_GetAndroidJNIEnv();
    if (!env)
        return;
    jclass cls = YouTubeClass(env);
    if (!cls)
        return;
    if (jmethodID m = env->GetStaticMethodID(cls, "cancel", "()V"))
        env->CallStaticVoidMethod(cls, m);
    env->ExceptionClear();
    env->DeleteLocalRef(cls);
}
