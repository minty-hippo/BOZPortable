// POSIX crash report: on SIGSEGV / SIGBUS / SIGILL / SIGFPE / SIGABRT print the fault, registers and a symbolized
// backtrace to stderr and to bo1_crash.log in the current folder, then die with the signal as usual.
#include <csignal>
#include <cstdio>
#include <cstring>
#include <cstdint>
#include <dlfcn.h>
#include <execinfo.h>
#include <unistd.h>
#include <fcntl.h>
#if defined(__APPLE__)
#include <sys/ucontext.h>
#else
#include <ucontext.h>
#endif

#include <setjmp.h>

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
    Out("[crash] (this report is also in bo1_crash.log)\n");
    if (s_fd >= 0)
        close(s_fd);
    signal(sig, SIG_DFL);
    raise(sig);
}
} // namespace

void Lin_InstallCrashHandler()
{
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
