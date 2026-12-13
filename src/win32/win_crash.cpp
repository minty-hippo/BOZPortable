// Windows crash report: on an unhandled exception write the fault, registers and a symbolized backtrace (names and lines
// from BO1Zombies.pdb next to the exe) to bo1_crash.log in the current folder, plus a minidump (bo1_crash.dmp) to open in
// Visual Studio or WinDbg; then let Windows end the process as usual. The macOS / Linux counterpart is lin_crash.cpp.
#include <windows.h>
#include <dbghelp.h>
#include <cstdio>
#include <cstring>

namespace
{
HANDLE s_file = INVALID_HANDLE_VALUE;
LONG s_entered = 0;

void Out(const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    const int n = _vsnprintf_s(buf, sizeof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    const DWORD len = n < 0 ? (DWORD)strlen(buf) : (DWORD)n;
    DWORD written = 0;
    if (s_file != INVALID_HANDLE_VALUE)
        WriteFile(s_file, buf, len, &written, nullptr);
    HANDLE err = GetStdHandle(STD_ERROR_HANDLE);
    if (err && err != INVALID_HANDLE_VALUE)
        WriteFile(err, buf, len, &written, nullptr);
    OutputDebugStringA(buf);
}

// "BO1Zombies.exe+0x1234" for any address
void ModuleOffset(DWORD64 addr, char *out, size_t outSize)
{
    HMODULE mod = nullptr;
    char path[MAX_PATH] = "?";
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)(ULONG_PTR)addr, &mod) &&
        mod)
    {
        GetModuleFileNameA(mod, path, sizeof(path));
        const char *slash = strrchr(path, '\\');
        _snprintf_s(out, outSize, _TRUNCATE, "%s+0x%llx", slash ? slash + 1 : path,
                    (unsigned long long)(addr - (DWORD64)(ULONG_PTR)mod));
    }
    else
        _snprintf_s(out, outSize, _TRUNCATE, "?");
}

const char *ExceptionName(DWORD code)
{
    switch (code)
    {
    case EXCEPTION_ACCESS_VIOLATION: return "access violation";
    case EXCEPTION_STACK_OVERFLOW: return "stack overflow";
    case EXCEPTION_ILLEGAL_INSTRUCTION: return "illegal instruction";
    case EXCEPTION_INT_DIVIDE_BY_ZERO: return "integer divide by zero";
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED: return "array bounds exceeded";
    case EXCEPTION_IN_PAGE_ERROR: return "in-page error";
    case EXCEPTION_PRIV_INSTRUCTION: return "privileged instruction";
    case EXCEPTION_BREAKPOINT: return "breakpoint";
    case 0xC0000409: return "stack buffer overrun / fail fast";
    case 0xE06D7363: return "C++ exception";
    default: return "exception";
    }
}

using SymInitialize_t = BOOL(WINAPI *)(HANDLE, PCSTR, BOOL);
using SymSetOptions_t = DWORD(WINAPI *)(DWORD);
using StackWalk64_t = BOOL(WINAPI *)(DWORD, HANDLE, HANDLE, LPSTACKFRAME64, PVOID, PREAD_PROCESS_MEMORY_ROUTINE64,
                                     PFUNCTION_TABLE_ACCESS_ROUTINE64, PGET_MODULE_BASE_ROUTINE64,
                                     PTRANSLATE_ADDRESS_ROUTINE64);
using SymFromAddr_t = BOOL(WINAPI *)(HANDLE, DWORD64, PDWORD64, PSYMBOL_INFO);
using SymGetLineFromAddr64_t = BOOL(WINAPI *)(HANDLE, DWORD64, PDWORD, PIMAGEHLP_LINE64);
using MiniDumpWriteDump_t = BOOL(WINAPI *)(HANDLE, DWORD, HANDLE, MINIDUMP_TYPE, PMINIDUMP_EXCEPTION_INFORMATION,
                                           PMINIDUMP_USER_STREAM_INFORMATION, PMINIDUMP_CALLBACK_INFORMATION);

LONG WINAPI OnCrash(EXCEPTION_POINTERS *ep)
{
    // one report: a second fault while reporting (or on another thread at the same time) just ends the process
    if (InterlockedExchange(&s_entered, 1))
        return EXCEPTION_CONTINUE_SEARCH;

    s_file = CreateFileA("bo1_crash.log", GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                         nullptr);
    const EXCEPTION_RECORD *er = ep->ExceptionRecord;
    CONTEXT *ctx = ep->ContextRecord;
    char where[MAX_PATH + 32];
    ModuleOffset((DWORD64)(ULONG_PTR)er->ExceptionAddress, where, sizeof(where));
    SYSTEMTIME st;
    GetLocalTime(&st);
    Out("\n[crash] %04d-%02d-%02d %02d:%02d:%02d  %s (0x%08lx) at %p (%s), thread %lu\n", st.wYear, st.wMonth, st.wDay,
        st.wHour, st.wMinute, st.wSecond, ExceptionName(er->ExceptionCode), er->ExceptionCode, er->ExceptionAddress,
        where, GetCurrentThreadId());
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2)
        Out("[crash] %s address 0x%llx\n",
            er->ExceptionInformation[0] == 0 ? "reading" : er->ExceptionInformation[0] == 1 ? "writing" : "executing",
            (unsigned long long)er->ExceptionInformation[1]);
#if defined(_M_X64)
    Out("  rax %016llx rbx %016llx rcx %016llx rdx %016llx\n", ctx->Rax, ctx->Rbx, ctx->Rcx, ctx->Rdx);
    Out("  rsi %016llx rdi %016llx rbp %016llx rsp %016llx\n", ctx->Rsi, ctx->Rdi, ctx->Rbp, ctx->Rsp);
    Out("  r8  %016llx r9  %016llx r10 %016llx r11 %016llx\n", ctx->R8, ctx->R9, ctx->R10, ctx->R11);
    Out("  r12 %016llx r13 %016llx r14 %016llx r15 %016llx\n", ctx->R12, ctx->R13, ctx->R14, ctx->R15);
    Out("  rip %016llx\n", ctx->Rip);
#endif

    HMODULE dbghelp = LoadLibraryA("dbghelp.dll");
    auto symInitialize = dbghelp ? (SymInitialize_t)GetProcAddress(dbghelp, "SymInitialize") : nullptr;
    auto symSetOptions = dbghelp ? (SymSetOptions_t)GetProcAddress(dbghelp, "SymSetOptions") : nullptr;
    auto stackWalk = dbghelp ? (StackWalk64_t)GetProcAddress(dbghelp, "StackWalk64") : nullptr;
    auto symFromAddr = dbghelp ? (SymFromAddr_t)GetProcAddress(dbghelp, "SymFromAddr") : nullptr;
    auto symLine = dbghelp ? (SymGetLineFromAddr64_t)GetProcAddress(dbghelp, "SymGetLineFromAddr64") : nullptr;
    auto tableAccess =
        dbghelp ? (PFUNCTION_TABLE_ACCESS_ROUTINE64)GetProcAddress(dbghelp, "SymFunctionTableAccess64") : nullptr;
    auto moduleBase = dbghelp ? (PGET_MODULE_BASE_ROUTINE64)GetProcAddress(dbghelp, "SymGetModuleBase64") : nullptr;
    auto writeDump = dbghelp ? (MiniDumpWriteDump_t)GetProcAddress(dbghelp, "MiniDumpWriteDump") : nullptr;

    const HANDLE process = GetCurrentProcess();
    const HANDLE thread = GetCurrentThread();
    bool symbols = false;
    if (symInitialize && symSetOptions)
    {
        symSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES | SYMOPT_FAIL_CRITICAL_ERRORS);
        symbols = symInitialize(process, nullptr, TRUE) != FALSE; // the exe's folder is searched for its .pdb
    }

#if defined(_M_X64)
    if (stackWalk && tableAccess && moduleBase)
    {
        Out("[crash] backtrace:\n");
        CONTEXT walk = *ctx; // StackWalk64 changes the context it is given
        STACKFRAME64 frame = {};
        frame.AddrPC.Offset = walk.Rip;
        frame.AddrPC.Mode = AddrModeFlat;
        frame.AddrFrame.Offset = walk.Rbp;
        frame.AddrFrame.Mode = AddrModeFlat;
        frame.AddrStack.Offset = walk.Rsp;
        frame.AddrStack.Mode = AddrModeFlat;
        for (int i = 0; i < 48; ++i)
        {
            if (!stackWalk(IMAGE_FILE_MACHINE_AMD64, process, thread, &frame, &walk, nullptr, tableAccess, moduleBase,
                           nullptr) ||
                !frame.AddrPC.Offset)
                break;
            const DWORD64 pc = frame.AddrPC.Offset;
            char mod[MAX_PATH + 32];
            ModuleOffset(pc, mod, sizeof(mod));
            char name[256] = "";
            char line[MAX_PATH + 32] = "";
            if (symbols && symFromAddr)
            {
                alignas(SYMBOL_INFO) char symBuf[sizeof(SYMBOL_INFO) + 256];
                SYMBOL_INFO *sym = (SYMBOL_INFO *)symBuf;
                memset(symBuf, 0, sizeof(symBuf));
                sym->SizeOfStruct = sizeof(SYMBOL_INFO);
                sym->MaxNameLen = 255;
                DWORD64 disp = 0;
                if (symFromAddr(process, pc, &disp, sym))
                    _snprintf_s(name, sizeof(name), _TRUNCATE, "%s+0x%llx", sym->Name, (unsigned long long)disp);
                IMAGEHLP_LINE64 li = {};
                li.SizeOfStruct = sizeof(li);
                DWORD lineDisp = 0;
                if (symLine && symLine(process, pc, &lineDisp, &li))
                {
                    const char *file = li.FileName ? li.FileName : "?";
                    const char *src = strstr(file, "\\src\\");
                    _snprintf_s(line, sizeof(line), _TRUNCATE, "  %s:%lu", src ? src + 1 : file, li.LineNumber);
                }
            }
            Out("  #%02d 0x%llx %s  %s%s\n", i, (unsigned long long)pc, mod, name, line);
        }
    }
#endif

    // a minidump next to the log: the threads' stacks and the memory they point at (BO1Zombies.pdb resolves it)
    if (writeDump)
    {
        HANDLE dump = CreateFileA("bo1_crash.dmp", GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL,
                                  nullptr);
        if (dump != INVALID_HANDLE_VALUE)
        {
            MINIDUMP_EXCEPTION_INFORMATION mei = {};
            mei.ThreadId = GetCurrentThreadId();
            mei.ExceptionPointers = ep;
            mei.ClientPointers = FALSE;
            const MINIDUMP_TYPE type =
                (MINIDUMP_TYPE)(MiniDumpWithIndirectlyReferencedMemory | MiniDumpScanMemory | MiniDumpWithThreadInfo);
            const BOOL ok = writeDump(process, GetCurrentProcessId(), dump, type, &mei, nullptr, nullptr);
            CloseHandle(dump);
            Out("[crash] %s\n", ok ? "minidump written to bo1_crash.dmp" : "could not write bo1_crash.dmp");
        }
    }
    Out("[crash] (this report is also in bo1_crash.log)\n");
    if (s_file != INVALID_HANDLE_VALUE)
    {
        FlushFileBuffers(s_file);
        CloseHandle(s_file);
        s_file = INVALID_HANDLE_VALUE;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
} // namespace

void Win_InstallCrashHandler()
{
    SetUnhandledExceptionFilter(OnCrash);
    // room on the main thread's stack for the report after a stack overflow
    ULONG guarantee = 64 * 1024;
    SetThreadStackGuarantee(&guarantee);
}
