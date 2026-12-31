// BOZportable: a sampling profiler built into the game, for systems where no outside one can attach (Android handhelds
// whose kernels refuse perf events, so simpleperf has nothing to sample with).
//
// Creating the file "profile_now" in the game folder starts it (adb: touch /sdcard/BOZportable/profile_now). It finds
// the threads that use the CPU (over one second), then interrupts each of them about 1000 times a second for ten
// seconds and records where it was, and writes main/bo1_profile.txt: per thread, the busiest code by symbol (dladdr) and
// by offset into its library (exact names: llvm-symbolizer on the unstripped library). The trigger file is removed.
// Linux and Android only (/proc, tgkill, the Linux ucontext layout); elsewhere (macOS) it does nothing.
#if defined(__linux__)
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include <cxxabi.h>
#include <dirent.h>
#include <dlfcn.h>
#include <signal.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>

namespace
{
constexpr int kMaxSamples = 1 << 16;
constexpr int kChain = 6;
struct ThreadSamples
{
    pid_t tid = 0;
    std::string name;
    double cpuPct = 0;
    std::atomic<int> count{ 0 };
    uintptr_t pc[kMaxSamples];
    uintptr_t lr[kMaxSamples];
    uintptr_t game[kMaxSamples]; // the first return address in the game's own library (frame-pointer walk)
    uintptr_t chain[kMaxSamples][kChain]; // lr, then the return addresses of the frame records (stacks outside the game)
};
uintptr_t s_gameLo, s_gameHi; // the game library's code: driver / libc time is charged to the game function above it
ThreadSamples *s_threads[8];
std::atomic<int> s_threadCount{ 0 };

int SlotFor(pid_t tid)
{
    const int n = s_threadCount.load(std::memory_order_acquire);
    for (int i = 0; i < n; ++i)
        if (s_threads[i]->tid == tid)
            return i;
    return -1;
}

void OnSample(int, siginfo_t *, void *ctx)
{
    const int slot = SlotFor((pid_t)syscall(SYS_gettid));
    if (slot < 0)
        return;
    ThreadSamples &t = *s_threads[slot];
    const int i = t.count.load(std::memory_order_relaxed);
    if (i >= kMaxSamples)
        return;
    const ucontext_t *uc = (const ucontext_t *)ctx;
#if defined(__aarch64__)
    t.pc[i] = (uintptr_t)uc->uc_mcontext.pc;
    t.lr[i] = (uintptr_t)uc->uc_mcontext.regs[30];
    // frame-pointer walk (x29) to the first frame in the game's library, when the sample is outside it
    uintptr_t g = 0;
    if (t.pc[i] >= s_gameLo && t.pc[i] < s_gameHi)
        g = t.pc[i];
    else if (t.lr[i] >= s_gameLo && t.lr[i] < s_gameHi)
        g = t.lr[i];
    else
    {
        uintptr_t fp = (uintptr_t)uc->uc_mcontext.regs[29];
        const uintptr_t sp = (uintptr_t)uc->uc_mcontext.sp;
        for (int depth = 0; depth < 24 && fp >= sp && fp < sp + (8u << 20) && !(fp & 7); ++depth)
        {
            const uintptr_t ret = ((const uintptr_t *)fp)[1];
            const uintptr_t next = ((const uintptr_t *)fp)[0];
            if (ret >= s_gameLo && ret < s_gameHi)
            {
                g = ret;
                break;
            }
            if (next <= fp)
                break;
            fp = next;
        }
    }
    t.game[i] = g;
    {
        t.chain[i][0] = t.lr[i];
        uintptr_t fp = (uintptr_t)uc->uc_mcontext.regs[29];
        const uintptr_t sp = (uintptr_t)uc->uc_mcontext.sp;
        int k = 1;
        for (; k < kChain && fp >= sp && fp < sp + (8u << 20) && !(fp & 7); ++k)
        {
            t.chain[i][k] = ((const uintptr_t *)fp)[1];
            const uintptr_t next = ((const uintptr_t *)fp)[0];
            if (next <= fp)
            {
                ++k;
                break;
            }
            fp = next;
        }
        for (; k < kChain; ++k)
            t.chain[i][k] = 0;
    }
#elif defined(__x86_64__)
    t.pc[i] = (uintptr_t)uc->uc_mcontext.gregs[REG_RIP];
    t.lr[i] = 0;
    t.game[i] = 0;
    for (int k = 0; k < kChain; ++k)
        t.chain[i][k] = 0;
#else
    t.pc[i] = t.lr[i] = t.game[i] = 0;
    for (int k = 0; k < kChain; ++k)
        t.chain[i][k] = 0;
#endif
    t.count.store(i + 1, std::memory_order_relaxed);
}

// user + system CPU ticks of a thread (/proc/self/task/<tid>/stat fields 14 and 15)
long long ThreadTicks(pid_t tid, std::string *name)
{
    char path[64];
    snprintf(path, sizeof(path), "/proc/self/task/%d/stat", (int)tid);
    FILE *f = fopen(path, "r");
    if (!f)
        return -1;
    char buf[1024] = {};
    fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    const char *open = strchr(buf, '('), *close = strrchr(buf, ')');
    if (!open || !close)
        return -1;
    if (name)
        name->assign(open + 1, close - open - 1);
    long long v[16] = {};
    int field = 3; // after "pid (comm)" comes field 3 (state)
    const char *p = close + 2;
    while (*p && field <= 15)
    {
        const char *sp = strchr(p, ' ');
        if (field == 14 || field == 15)
            v[field] = atoll(p);
        if (!sp)
            break;
        p = sp + 1;
        ++field;
    }
    return v[14] + v[15];
}

std::vector<pid_t> Threads()
{
    std::vector<pid_t> out;
    if (DIR *d = opendir("/proc/self/task"))
    {
        while (dirent *e = readdir(d))
            if (e->d_name[0] >= '0' && e->d_name[0] <= '9')
                out.push_back((pid_t)atoi(e->d_name));
        closedir(d);
    }
    return out;
}

std::string Describe(uintptr_t pc, std::string *where)
{
    Dl_info di{};
    if (!pc || !dladdr((void *)pc, &di))
    {
        if (where)
            *where = "?";
        return "?";
    }
    const char *mod = di.dli_fname ? strrchr(di.dli_fname, '/') : nullptr;
    mod = mod ? mod + 1 : (di.dli_fname ? di.dli_fname : "?");
    char off[96];
    snprintf(off, sizeof(off), "%s+0x%zx", mod, (size_t)(pc - (uintptr_t)di.dli_fbase));
    if (where)
        *where = off;
    if (!di.dli_sname)
        return std::string(mod) + " (no symbol)";
    int st = 0;
    char *dm = abi::__cxa_demangle(di.dli_sname, nullptr, nullptr, &st);
    std::string s = st == 0 && dm ? dm : di.dli_sname;
    free(dm);
    const size_t paren = s.find('(');
    if (paren != std::string::npos)
        s.resize(paren); // the name without its parameter list
    return s;
}

void Report(const std::string &outPath, int seconds)
{
    FILE *f = fopen(outPath.c_str(), "w");
    if (!f)
        return;
    fprintf(f, "BOZportable sampling profile: %d s at ~1000 Hz per busy thread\n", seconds);
    const int n = s_threadCount.load();
    for (int t = 0; t < n; ++t)
    {
        ThreadSamples &ts = *s_threads[t];
        const int cnt = ts.count.load();
        fprintf(f, "\n=== thread %d '%s' (%.0f%% CPU before sampling): %d samples\n", (int)ts.tid, ts.name.c_str(), ts.cpuPct, cnt);
        std::map<std::string, int> byFunc, byCaller;
        std::map<uintptr_t, int> byPc;
        for (int i = 0; i < cnt; ++i)
        {
            ++byFunc[Describe(ts.pc[i], nullptr)];
            ++byPc[ts.pc[i]];
            if (ts.lr[i])
                ++byCaller[Describe(ts.pc[i], nullptr) + "  <-  " + Describe(ts.lr[i], nullptr)];
        }
        std::vector<std::pair<int, std::string>> v;
        for (auto &kv : byFunc)
            v.push_back({ kv.second, kv.first });
        std::sort(v.rbegin(), v.rend());
        fprintf(f, "-- by function\n");
        for (size_t i = 0; i < v.size() && i < 45; ++i)
            fprintf(f, "%6.2f%%  %s\n", 100.0 * v[i].first / std::max(1, cnt), v[i].second.c_str());
        v.clear();
        for (auto &kv : byCaller)
            v.push_back({ kv.second, kv.first });
        std::sort(v.rbegin(), v.rend());
        {
            std::map<std::string, int> byGame;
            for (int i = 0; i < cnt; ++i)
                ++byGame[ts.game[i] ? Describe(ts.game[i], nullptr) : std::string("(outside the game's code)")];
            std::vector<std::pair<int, std::string>> g;
            for (auto &kv : byGame)
                g.push_back({ kv.second, kv.first });
            std::sort(g.rbegin(), g.rend());
            fprintf(f, "-- by the game's own function (time in drivers / libc charged to the game function that called)\n");
            for (size_t i = 0; i < g.size() && i < 40; ++i)
                fprintf(f, "%6.2f%%  %s\n", 100.0 * g[i].first / std::max(1, cnt), g[i].second.c_str());
            std::map<uintptr_t, int> byGamePc;
            for (int i = 0; i < cnt; ++i)
                if (ts.game[i] && ts.game[i] != ts.pc[i])
                    ++byGamePc[ts.game[i]];
            std::vector<std::pair<int, uintptr_t>> gp;
            for (auto &kv : byGamePc)
                gp.push_back({ kv.second, kv.first });
            std::sort(gp.rbegin(), gp.rend());
            fprintf(f, "-- game call sites into drivers / libc (return addresses)\n");
            for (size_t i = 0; i < gp.size() && i < 30; ++i)
            {
                std::string where;
                const std::string fn = Describe(gp[i].second, &where);
                fprintf(f, "%6.2f%%  %s  %s\n", 100.0 * gp[i].first / std::max(1, cnt), where.c_str(), fn.c_str());
            }
        }
        fprintf(f, "-- by function <- caller (lr)\n");
        for (size_t i = 0; i < v.size() && i < 30; ++i)
            fprintf(f, "%6.2f%%  %s\n", 100.0 * v[i].first / std::max(1, cnt), v[i].second.c_str());
        // stacks of the time outside the game's code (drivers, libc, the kernel's doors): pc <- lr <- frame records
        {
            std::map<std::string, int> stacks;
            for (int i = 0; i < cnt; ++i)
            {
                if (ts.pc[i] >= s_gameLo && ts.pc[i] < s_gameHi)
                    continue;
                std::string key, w;
                const std::string fn = Describe(ts.pc[i], &w);
                key = fn + " [" + w + "]";
                for (int k = 0; k < kChain && ts.chain[i][k]; ++k)
                {
                    const std::string f2 = Describe(ts.chain[i][k], &w);
                    key += "\n        <- " + f2 + " [" + w + "]";
                }
                ++stacks[key];
            }
            std::vector<std::pair<int, std::string>> sv;
            for (auto &kv : stacks)
                sv.push_back({ kv.second, kv.first });
            std::sort(sv.rbegin(), sv.rend());
            fprintf(f, "-- stacks outside the game's code\n");
            for (size_t i = 0; i < sv.size() && i < 25; ++i)
                fprintf(f, "%6.2f%%  %s\n", 100.0 * sv[i].first / std::max(1, cnt), sv[i].second.c_str());
        }
        // the hottest exact addresses, as library offsets (llvm-symbolizer --obj=<unstripped lib> 0x...)
        std::vector<std::pair<int, uintptr_t>> pcs;
        for (auto &kv : byPc)
            pcs.push_back({ kv.second, kv.first });
        std::sort(pcs.rbegin(), pcs.rend());
        fprintf(f, "-- hottest addresses\n");
        for (size_t i = 0; i < pcs.size() && i < 60; ++i)
        {
            std::string where;
            const std::string fn = Describe(pcs[i].second, &where);
            fprintf(f, "%6.2f%%  %s  %s\n", 100.0 * pcs[i].first / std::max(1, cnt), where.c_str(), fn.c_str());
        }
    }
    fclose(f);
    // every sample's place in the game's own code, for symbolizing offline (the game has no exported symbols):
    // "<thread> <pc> <game>" as offsets into the game's file (0: not in it)
    const std::string rawPath = outPath.substr(0, outPath.rfind('.')) + "_raw.txt";
    if (FILE *r = fopen(rawPath.c_str(), "w"))
    {
        Dl_info gi{};
        const uintptr_t base = dladdr((void *)&Report, &gi) ? (uintptr_t)gi.dli_fbase : 0;
        for (int t = 0; t < n; ++t)
        {
            ThreadSamples &ts = *s_threads[t];
            const int cnt = ts.count.load();
            for (int i = 0; i < cnt; ++i)
            {
                auto inGame = [&](uintptr_t a) -> uintptr_t {
                    Dl_info di{};
                    return a && dladdr((void *)a, &di) && (uintptr_t)di.dli_fbase == base ? a - base : 0;
                };
                // (the game's caller: the walked one, else the link register's)
                const uintptr_t pc = inGame(ts.pc[i]);
                uintptr_t g = inGame(ts.game[i]);
                if (!g && !pc)
                {
                    g = inGame(ts.lr[i]);
                    for (int k = 0; !g && k < kChain; ++k)
                        g = inGame(ts.chain[i][k]);
                }
                fprintf(r, "%d %zx %zx\n", (int)ts.tid, (size_t)pc, (size_t)g);
            }
        }
        fclose(r);
    }
}

void RunProfile(const std::string &dir)
{
    const int kSeconds = 10;
    // the busy threads: CPU ticks over one second
    std::map<pid_t, long long> before;
    for (pid_t t : Threads())
        before[t] = ThreadTicks(t, nullptr);
    std::this_thread::sleep_for(std::chrono::seconds(1));
    const long hz = sysconf(_SC_CLK_TCK) > 0 ? sysconf(_SC_CLK_TCK) : 100;
    std::vector<std::pair<double, pid_t>> busy;
    const pid_t self = (pid_t)syscall(SYS_gettid);
    for (pid_t t : Threads())
    {
        if (t == self || !before.count(t))
            continue;
        const double pct = 100.0 * (double)(ThreadTicks(t, nullptr) - before[t]) / (double)hz;
        if (pct >= 15.0)
            busy.push_back({ pct, t });
    }
    std::sort(busy.rbegin(), busy.rend());
    s_threadCount.store(0);
    for (auto &b : busy)
    {
        const int n = s_threadCount.load();
        if (n >= 8)
            break;
        if (!s_threads[n])
            s_threads[n] = new ThreadSamples;
        s_threads[n]->tid = b.second;
        s_threads[n]->cpuPct = b.first;
        s_threads[n]->count.store(0);
        ThreadTicks(b.second, &s_threads[n]->name);
        s_threadCount.store(n + 1, std::memory_order_release);
    }
    const int n = s_threadCount.load();
    const pid_t pid = getpid();
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(kSeconds);
    while (std::chrono::steady_clock::now() < end)
    {
        for (int i = 0; i < n; ++i)
            syscall(SYS_tgkill, pid, s_threads[i]->tid, SIGPROF);
        std::this_thread::sleep_for(std::chrono::microseconds(1000));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50)); // the last signals handled; none are sent after this
    Report(dir + "/main/bo1_profile.txt", kSeconds);
    s_threadCount.store(0);
}
} // namespace

void Lin_InstallSampleProfiler(const char *gameDir)
{
    if (!gameDir || !*gameDir)
        return;
    {
        // the game's library (the one holding this function): its address range from /proc/self/maps
        Dl_info di{};
        if (dladdr((void *)&Lin_InstallSampleProfiler, &di) && di.dli_fname)
            if (FILE *m = fopen("/proc/self/maps", "r"))
            {
                char line[512];
                while (fgets(line, sizeof(line), m))
                {
                    if (!strstr(line, di.dli_fname))
                        continue;
                    unsigned long lo = 0, hi = 0;
                    if (sscanf(line, "%lx-%lx", &lo, &hi) == 2)
                    {
                        if (!s_gameLo || lo < s_gameLo)
                            s_gameLo = lo;
                        if (hi > s_gameHi)
                            s_gameHi = hi;
                    }
                }
                fclose(m);
            }
    }
    struct sigaction sa{};
    sa.sa_sigaction = OnSample;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGPROF, &sa, nullptr);
    const std::string dir = gameDir;
    std::thread([dir] {
        const std::string trigger = dir + "/profile_now";
        for (;;)
        {
            std::this_thread::sleep_for(std::chrono::seconds(2));
            if (access(trigger.c_str(), F_OK) != 0)
                continue;
            unlink(trigger.c_str());
            RunProfile(dir);
        }
    }).detach();
}
#else
void Lin_InstallSampleProfiler(const char *) {}
#endif
