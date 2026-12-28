// POSIX crash report: on SIGSEGV / SIGBUS / SIGILL / SIGFPE / SIGABRT print the fault, registers and a symbolized
// backtrace to stderr and to bo1_crash.log in the current folder, then die with the signal as usual.
#include <csignal>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <cstdlib>
#include <dlfcn.h>
#if defined(__ANDROID__) && __ANDROID_API__ < 33
// bionic's backtrace() arrives with Android 13: the unwinder's (src/android/and_sys.cpp)
int BO1And_Backtrace(void **frames, int max);
#define backtrace(f, n) BO1And_Backtrace((f), (n))
#else
#include <execinfo.h>
#endif
#include <unistd.h>
#include <fcntl.h>
#if defined(__APPLE__)
#include <sys/ucontext.h>
#else
#include <ucontext.h>
#endif

#include <setjmp.h>
#include <pthread.h>
#include <atomic>
#include <dirent.h>
#if defined(__APPLE__)
#include <mach/mach.h>
#else
#include <sys/syscall.h>
#endif
#include <ctime>
#include <string>
#include <thread>
#include <chrono>

// Faultable sections (BO1_TryFaultable): a SIGSEGV/SIGBUS inside one returns to it instead of killing the game.
static thread_local sigjmp_buf *t_faultJmp;

bool BO1_TryFaultable(void (*fn)())
{
    sigjmp_buf jb;
    sigjmp_buf *prev = t_faultJmp;
    if (sigsetjmp(jb, 1))
    {
        t_faultJmp = prev;
        return false;
    }
    t_faultJmp = &jb;
    fn();
    t_faultJmp = prev;
    return true;
}

void Scr_SP_CrashStack(void (*out)(const char *)); // game_sp/scr_sp_debug.cpp

namespace
{
int s_fd = -1;

void Out(const char *s)
{
    const size_t n = strlen(s);
    (void)!write(2, s, n);
    if (s_fd >= 0)
        (void)!write(s_fd, s, n);
}

void Frame(int i, void *addr)
{
    char line[1024];
    Dl_info di{};
    if (dladdr(addr, &di) && di.dli_fname)
    {
        const char *mod = strrchr(di.dli_fname, '/');
        mod = mod ? mod + 1 : di.dli_fname;
        snprintf(line, sizeof(line), "  #%02d %p %s+0x%lx  %s+0x%lx\n", i, addr, mod,
                 (unsigned long)((uintptr_t)addr - (uintptr_t)di.dli_fbase), di.dli_sname ? di.dli_sname : "?",
                 (unsigned long)(di.dli_saddr ? (uintptr_t)addr - (uintptr_t)di.dli_saddr : 0));
    }
    else
        snprintf(line, sizeof(line), "  #%02d %p\n", i, addr);
    Out(line);
}

void OnCrash(int sig, siginfo_t *si, void *uctx)
{
    if ((sig == SIGSEGV || sig == SIGBUS) && t_faultJmp)
        siglongjmp(*t_faultJmp, 1);
    s_fd = open("bo1_crash.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    char line[512];
    snprintf(line, sizeof(line), "\n[crash] signal %d (%s) at address %p\n", sig, strsignal(sig), si ? si->si_addr : nullptr);
    Out(line);
    void *pc = nullptr;
#if defined(__APPLE__) && defined(__aarch64__)
    if (uctx)
    {
        auto *mc = ((ucontext_t *)uctx)->uc_mcontext;
        pc = (void *)mc->__ss.__pc;
        snprintf(line, sizeof(line), "[crash] pc %p lr %p sp %p fp %p\n", pc, (void *)mc->__ss.__lr, (void *)mc->__ss.__sp,
                 (void *)mc->__ss.__fp);
        Out(line);
        for (int r = 0; r < 29; r += 4)
        {
            snprintf(line, sizeof(line), "  x%-2d %016llx  x%-2d %016llx  x%-2d %016llx  x%-2d %016llx\n", r,
                     (unsigned long long)mc->__ss.__x[r], r + 1, (unsigned long long)(r + 1 < 29 ? mc->__ss.__x[r + 1] : 0),
                     r + 2, (unsigned long long)(r + 2 < 29 ? mc->__ss.__x[r + 2] : 0), r + 3,
                     (unsigned long long)(r + 3 < 29 ? mc->__ss.__x[r + 3] : 0));
            Out(line);
        }
        Out("[crash] at:\n");
        Frame(0, pc);
        Frame(0, (void *)mc->__ss.__lr);
    }
#elif defined(__x86_64__) && defined(__linux__)
    if (uctx)
    {
        pc = (void *)((ucontext_t *)uctx)->uc_mcontext.gregs[REG_RIP];
        Out("[crash] at:\n");
        Frame(0, pc);
    }
#endif
    Out("[crash] backtrace:\n");
    void *frames[64];
    const int n = backtrace(frames, 64);
    for (int i = 0; i < n; ++i)
        Frame(i, frames[i]);
    // the scripts running (a crash in the script VM: which script)
    Scr_SP_CrashStack(Out);
    Out("[crash] (this report is also in bo1_crash.log)\n");
    if (s_fd >= 0)
        close(s_fd);
    signal(sig, SIG_DFL);
    raise(sig);
}
} // namespace

void Lin_InstallCrashHandler()
{
    // a report from an earlier run is kept as .prev, so a log zip never passes an old crash off as this run's
    rename("bo1_crash.log", "bo1_crash.log.prev");
    rename("bo1_hang.log", "bo1_hang.log.prev");
    static char altstack[64 * 1024];
    stack_t ss{};
    ss.ss_sp = altstack;
    ss.ss_size = sizeof(altstack);
    sigaltstack(&ss, nullptr);
    struct sigaction sa{};
    sa.sa_sigaction = OnCrash;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    for (int sig : {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGTRAP})
        sigaction(sig, &sa, nullptr);
}

// Hang report: the main loop calls Lin_HangHeartbeat once a frame; when it hasn't for 6 s, a watchdog thread asks the
// main thread (SIGUSR2) for its stack and writes it to bo1_hang.log (and stderr), then again every 10 s while it stays
// stuck, so a freeze ("the game stopped and had to be closed") leaves the place it stopped in.
namespace
{
std::atomic<uint64_t> s_beat{ 0 };
pthread_t s_mainThread;
int s_hangFd = -1;

void HangOut(const char *s)
{
    const size_t n = strlen(s);
    (void)!write(2, s, n);
    if (s_hangFd >= 0)
        (void)!write(s_hangFd, s, n);
}

void OnHangDump(int, siginfo_t *, void *)
{
    {
        // which thread this is (the main thread's own dump is labelled by the watchdog)
        char name[64] = {};
        pthread_getname_np(pthread_self(), name, sizeof(name));
        if (!pthread_equal(pthread_self(), s_mainThread))
        {
            char line[160];
            snprintf(line, sizeof(line), "[hang] thread \"%s\":\n", name[0] ? name : "(no name)");
            HangOut(line);
        }
    }
    void *frames[64];
    const int n = backtrace(frames, 64);
    char line[1024];
    for (int i = 0; i < n; ++i)
    {
        Dl_info di{};
        if (dladdr(frames[i], &di) && di.dli_fname)
        {
            const char *mod = strrchr(di.dli_fname, '/');
            mod = mod ? mod + 1 : di.dli_fname;
            snprintf(line, sizeof(line), "  #%02d %p %s+0x%lx  %s+0x%lx\n", i, frames[i], mod,
                     (unsigned long)((uintptr_t)frames[i] - (uintptr_t)di.dli_fbase), di.dli_sname ? di.dli_sname : "?",
                     (unsigned long)(di.dli_saddr ? (uintptr_t)frames[i] - (uintptr_t)di.dli_saddr : 0));
        }
        else
            snprintf(line, sizeof(line), "  #%02d %p\n", i, frames[i]);
        HangOut(line);
    }
}

// every thread but the main one and the caller: each writes its own stack (OnHangDump)
void DumpOtherThreads()
{
    // what the main thread waits on is usually there (a worker stuck in a job, the sound thread)
    HangOut("[hang] the other threads:\n");
    const pthread_t self = pthread_self();
#if defined(__APPLE__)
    thread_act_array_t list = nullptr;
    mach_msg_type_number_t count = 0;
    if (task_threads(mach_task_self(), &list, &count) == KERN_SUCCESS)
    {
        for (mach_msg_type_number_t t = 0; t < count; ++t)
        {
            const pthread_t pt = pthread_from_mach_thread_np(list[t]);
            if (pt && !pthread_equal(pt, self) && !pthread_equal(pt, s_mainThread))
            {
                pthread_kill(pt, SIGUSR2);
                std::this_thread::sleep_for(std::chrono::milliseconds(60));
            }
            mach_port_deallocate(mach_task_self(), list[t]);
        }
        vm_deallocate(mach_task_self(), (vm_address_t)list, count * sizeof(thread_act_t));
    }
#else
    const long me = syscall(SYS_gettid);
    if (DIR *d = opendir("/proc/self/task"))
    {
        while (dirent *e = readdir(d))
        {
            const long tid = atol(e->d_name);
            if (tid <= 0 || tid == me || tid == getpid())
                continue;
            syscall(SYS_tgkill, getpid(), tid, SIGUSR2);
            std::this_thread::sleep_for(std::chrono::milliseconds(60));
        }
        closedir(d);
    }
#endif
}
} // namespace

// a stall the game noticed itself (a sound update that does not finish): every thread's stack to bo1_hang.log, once
void BO1_DumpAllThreads(const char *why)
{
    static std::atomic<bool> s_done{ false };
    if (s_done.exchange(true))
        return;
    if (s_hangFd < 0)
        s_hangFd = open("bo1_hang.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
    std::string reason = why ? why : "a stall";
    // from a thread of its own: the caller (the main thread) is dumped like every other and doesn't wait for it
    std::thread([reason]() {
        char line[256];
        snprintf(line, sizeof(line), "\n[hang] %s; the main thread's stack:\n", reason.c_str());
        HangOut(line);
        pthread_kill(s_mainThread, SIGUSR2);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        DumpOtherThreads();
    }).detach();
}

namespace
{
} // namespace

void Lin_HangHeartbeat()
{
    s_beat.fetch_add(1, std::memory_order_relaxed);
}

void Lin_InstallHangWatchdog()
{
    s_mainThread = pthread_self();
    struct sigaction sa{};
    sa.sa_sigaction = OnHangDump;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGUSR2, &sa, nullptr);
    std::thread([] {
        uint64_t last = s_beat.load();
        int stuckMs = 0, dumps = 0;
        const time_t start = time(nullptr);
        for (;;)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            const uint64_t now = s_beat.load(std::memory_order_relaxed);
            if (now != last || now == 0) // not started yet, or moving
            {
                if (dumps > 0 && now != last)
                {
                    HangOut("[hang] the main thread is moving again\n");
                    dumps = 0;
                }
                last = now;
                stuckMs = 0;
                continue;
            }
            stuckMs += 500;
            if (stuckMs < 6000 || (stuckMs - 6000) % 10000 != 0 || dumps >= 6)
                continue;
            if (s_hangFd < 0)
                s_hangFd = open("bo1_hang.log", O_WRONLY | O_CREAT | O_TRUNC, 0644);
            char line[256];
            snprintf(line, sizeof(line), "\n[hang] the main thread has not finished a frame for %d s (%ld s after start); its stack:\n",
                     stuckMs / 1000, (long)(time(nullptr) - start));
            HangOut(line);
            pthread_kill(s_mainThread, SIGUSR2);
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            if (dumps == 0)
            {
                DumpOtherThreads();
            }
            ++dumps;
        }
    }).detach();
}
