#include "crash_recorder.h"
#include "call_trace.h"

#include <cstdio>
#include <cwchar>

static HANDLE g_crashLog = INVALID_HANDLE_VALUE;
static HMODULE g_selfModule = nullptr;
static volatile LONG g_inHandler = 0;
static PVOID g_handler = nullptr;

static void AppendRaw(const char* text, DWORD len) {
    if (g_crashLog == INVALID_HANDLE_VALUE || !text || len == 0) return;
    DWORD written = 0;
    WriteFile(g_crashLog, text, len, &written, nullptr);
    FlushFileBuffers(g_crashLog);
}

static void Append(const char* text) {
    if (!text) return;
    AppendRaw(text, (DWORD)lstrlenA(text));
}

static void DescribeAddress(ULONG_PTR address, char* out, size_t count);

// ---------------------------------------------------------------------------
// stack unwinding
// ---------------------------------------------------------------------------
// x64 unwinding needs the RUNTIME_FUNCTION table, which lives in the exception directory of
// the module that owns the address. RtlLookupFunctionEntry consults it; RtlVirtualUnwind
// then produces the caller's frame. This is the only way to recover the real call chain of
// a fault, since the handler itself runs on the dispatcher's stack.

#if defined(_M_X64) || defined(__x86_64__)
#define CRASH_RECORDER_X64 1
#endif

#ifdef CRASH_RECORDER_X64

// Declared dynamically because the exact prototypes are not exposed by every SDK version.
// The signatures must match ntdll exactly - getting them wrong yields a single bogus frame
// instead of a call chain, which is exactly the failure mode that wastes debugging time.
//
//   PRUNTIME_FUNCTION RtlLookupFunctionEntry(DWORD64 ControlPc, PDWORD64 ImageBase,
//                                           PUNWIND_HISTORY_TABLE HistoryTable);
//   PEXCEPTION_ROUTINE RtlVirtualUnwind(ULONG HandlerType, DWORD64 ImageBase,
//                                       DWORD64 ControlPc, PRUNTIME_FUNCTION FunctionEntry,
//                                       PCONTEXT ContextRecord, PVOID* HandlerData,
//                                       PDWORD64 EstablisherFrame,
//                                       PKNONVOLATILE_CONTEXT_POINTERS ContextPointers);
typedef PRUNTIME_FUNCTION(NTAPI* PFN_LookupFunctionEntry)(DWORD64, PDWORD64, PVOID);
typedef PEXCEPTION_ROUTINE(NTAPI* PFN_VirtualUnwind)(
    ULONG, DWORD64, DWORD64, PRUNTIME_FUNCTION, PCONTEXT,
    PVOID*, PDWORD64, PVOID);

static void WalkStackFromContextImpl(CONTEXT* ctx, char* line, int lineSize,
                                     char* frame, int frameSize) {
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (!ntdll) { Append("  (ntdll unavailable)\r\n"); return; }

    PFN_LookupFunctionEntry lookup =
        (PFN_LookupFunctionEntry)(void*)GetProcAddress(ntdll, "RtlLookupFunctionEntry");
    PFN_VirtualUnwind unwind =
        (PFN_VirtualUnwind)(void*)GetProcAddress(ntdll, "RtlVirtualUnwind");
    if (!lookup || !unwind) { Append("  (unwind API unavailable)\r\n"); return; }

    CONTEXT c = *ctx;
    ULONG64 est = 0;
    for (int depth = 0; depth < 40; ++depth) {
        const DWORD64 pc = c.Rip;
        if (!pc) break;

        DescribeAddress((ULONG_PTR)pc, frame, (size_t)frameSize);
        wsprintfA(line, "  [%02d] %s", depth, frame);
        Append(line);
        Append("\r\n");

        DWORD64 imageBase = 0;
        PRUNTIME_FUNCTION fn = lookup(pc, &imageBase, nullptr);
        if (!fn) {
            // Leaf function: the return address sits at the top of the stack.
            if (!c.Rsp) break;
            ULONG64 ret = 0;
            // RSP can point into a guard/decommitted page inside VM-packed code.
            __try { ret = *(volatile ULONG64*)c.Rsp; } __except (EXCEPTION_EXECUTE_HANDLER) { break; }
            if (ret <= pc || ret == 0) break;
            c.Rip = ret;
            c.Rsp += 8;
            continue;
        }

        PVOID handlerData = nullptr;
        ULONG64 establisher = 0;
        const ULONG64 oldRip = c.Rip;
        const ULONG64 oldRsp = c.Rsp;
        // UNW_FLAG_NHANDLER (0): just unwind, do not run any language handler.
        // VM-packed code can carry junk unwind metadata; a fault inside RtlVirtualUnwind
        // would kill this handler process-wide and truncate the crash log. Degrade to the
        // leaf-frame pop instead, which still yields a usable (if shorter) chain.
        __try {
            unwind(0 /*HandlerType*/, imageBase, pc, fn, &c, &handlerData, &establisher, nullptr);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            c.Rip = oldRip; c.Rsp = oldRsp;
            if (!c.Rsp) break;
            ULONG64 ret = 0;
            __try { ret = *(volatile ULONG64*)c.Rsp; } __except (EXCEPTION_EXECUTE_HANDLER) { break; }
            if (!ret || ret <= pc) break;
            c.Rip = ret; c.Rsp += 8;
        }
        if (c.Rip == oldRip && c.Rsp == oldRsp) break;  // no progress, avoid a loop
    }
}

#else

static void WalkStackFromContextImpl(CONTEXT*, char* line, int lineSize,
                                     char* frame, int frameSize) {
    Append("  (unwinding implemented for x64 only)\r\n");
}

#endif

static void WalkStackFromContext(CONTEXT* ctx, char* line, int lineSize,
                                 char* frame, int frameSize) {
    if (!ctx) { Append("  (no context record)\r\n"); return; }
    WalkStackFromContextImpl(ctx, line, lineSize, frame, frameSize);
}

void OpenCrashLog() {
    if (g_crashLog != INVALID_HANDLE_VALUE) return;

    wchar_t dir[MAX_PATH] = {};
    if (g_selfModule) {
        DWORD n = GetModuleFileNameW(g_selfModule, dir, MAX_PATH);
        if (n != 0 && n < MAX_PATH) {
            for (DWORD i = n; i > 0; --i) {
                if (dir[i - 1] == L'\\' || dir[i - 1] == L'/') { dir[i] = L'\0'; break; }
            }
        }
    }

    wchar_t path[MAX_PATH] = {};
    if (dir[0]) {
        swprintf_s(path, L"%sd3d11_proxy-crash.log", dir);
        g_crashLog = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (g_crashLog != INVALID_HANDLE_VALUE) return;
    }

    wchar_t fallback[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", fallback, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        swprintf_s(path, L"%s\\d3d11_proxy-crash.log", fallback);
        g_crashLog = CreateFileW(path, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                 nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
}

// Resolves an address to "module+offset", or "(unresolved)" when it is not inside any module.
static void DescribeAddress(ULONG_PTR address, char* out, size_t count) {
    out[0] = '\0';
    HMODULE mod = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCWSTR)address, &mod) || !mod) {
        wsprintfA(out, "0x%p (unresolved)", (void*)address);
        return;
    }

    wchar_t modPath[MAX_PATH] = {};
    GetModuleFileNameW(mod, modPath, MAX_PATH);
    const wchar_t* base = modPath;
    for (const wchar_t* p = modPath; *p; ++p) {
        if (*p == L'\\' || *p == L'/') base = p + 1;
    }

    char modName[MAX_PATH] = {};
    WideCharToMultiByte(CP_ACP, 0, base, -1, modName, MAX_PATH, nullptr, nullptr);
    const ULONG_PTR offset = address - (ULONG_PTR)mod;
    // wsprintfA has no 64-bit length modifier, so the offset is emitted in two 32-bit halves.
    // Module-relative offsets fit in 32 bits for any real DLL, but printing both keeps it
    // correct even for an enormous image.
    const unsigned long lo = (unsigned long)(offset & 0xFFFFFFFFu);
    const unsigned long hi = (unsigned long)(offset >> 32);
    if (hi != 0) {
        wsprintfA(out, "0x%p %s+0x%lX%08lX", (void*)address, modName, hi, lo);
    } else {
        wsprintfA(out, "0x%p %s+0x%lX", (void*)address, modName, lo);
    }
}

static LONG CALLBACK CrashHandler(EXCEPTION_POINTERS* info) {
    if (!info || !info->ExceptionRecord) return EXCEPTION_CONTINUE_SEARCH;

    const DWORD code = info->ExceptionRecord->ExceptionCode;
    // Only record genuine faults; C++ exceptions and debug prints flow through VEH constantly.
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION &&
        code != EXCEPTION_IN_PAGE_ERROR && code != EXCEPTION_STACK_OVERFLOW &&
        code != EXCEPTION_PRIV_INSTRUCTION && code != EXCEPTION_INT_DIVIDE_BY_ZERO) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    // Block re-entry: a fault inside this handler must not recurse.
    if (InterlockedExchange(&g_inHandler, 1) != 0) return EXCEPTION_CONTINUE_SEARCH;

    char line[512];
    char where[320];
    char frame[320];

    wsprintfA(line, "\r\n=== CRASH RECORDER ===\r\n");
    Append(line);

    wsprintfA(line, "exception code : 0x%08lX", code);
    Append(line);
    const char* kind = "";
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION: kind = " (EXCEPTION_ACCESS_VIOLATION)"; break;
    case EXCEPTION_ILLEGAL_INSTRUCTION: kind = " (ILLEGAL_INSTRUCTION)"; break;
    case EXCEPTION_IN_PAGE_ERROR: kind = " (IN_PAGE_ERROR)"; break;
    case EXCEPTION_STACK_OVERFLOW: kind = " (STACK_OVERFLOW)"; break;
    case EXCEPTION_PRIV_INSTRUCTION: kind = " (PRIV_INSTRUCTION)"; break;
    case EXCEPTION_INT_DIVIDE_BY_ZERO: kind = " (INT_DIVIDE_BY_ZERO)"; break;
    default: break;
    }
    Append(kind);
    Append("\r\n");

    DescribeAddress((ULONG_PTR)info->ExceptionRecord->ExceptionAddress, where, sizeof(where));
    wsprintfA(line, "fault address  : %s", where);
    Append(line);
    Append("\r\n");

    // For an AV, Argument 0 says read/write/execute and Argument 1 is the address touched.
    if (code == EXCEPTION_ACCESS_VIOLATION && info->ExceptionRecord->NumberParameters >= 2) {
        const ULONG_PTR op = info->ExceptionRecord->ExceptionInformation[0];
        const ULONG_PTR addr = info->ExceptionRecord->ExceptionInformation[1];
        const char* opName = (op == 0) ? "read" : (op == 1) ? "write" : (op == 8) ? "execute" : "?";
        wsprintfA(line, "access         : %s at 0x%p", opName, (void*)addr);
        Append(line);
        Append("\r\n");
    }

    wsprintfA(line, "thread id      : %lu", GetCurrentThreadId());
    Append(line);
    Append("\r\n");

    // Walk the *faulting* stack. RtlCaptureStackBackTrace captures the handler's own stack,
    // where the exception dispatcher and every registered VEH sit on top of the real frames,
    // so it shows dispatch machinery instead of the faulting call chain. Unwinding from the
    // CONTEXT record of the fault gives the genuine sequence of callers.
    // The tail of hooked calls right before the fault. This is what ties a crash that
    // happens far from the proxy back to the exact D3D11 call the engine was making.
    // The sequence number is always reported: an empty ring is itself a finding, because
    // it proves the faulting process had not made a single hooked call yet (and is likely
    // not the process that owns the device the engine is using).
    // This is dumped BEFORE the stack walk: a fault inside the unwinder (VM-packed code
    // carries junk unwind metadata) previously truncated the log before this section ran.
    wsprintfA(line, "trace seq      : %lu\r\n", TraceCurrentSeq());
    Append(line);
    TraceDumpRecent([](const char* text) { AppendRaw(text, (DWORD)lstrlenA(text)); }, 512);
    if (TraceCurrentSeq() == 0) {
        Append("  (ring empty: this process never made a hooked D3D11 call)\r\n");
    }

    Append("stack (unwound from faulting context):\r\n");
    WalkStackFromContext(info->ContextRecord, line, sizeof(line), frame, sizeof(frame));

    Append("=== END CRASH RECORDER ===\r\n");

    // Let the engine's and the publisher SDK's handlers run unchanged.
    return EXCEPTION_CONTINUE_SEARCH;
}

void InstallCrashRecorder(HMODULE selfModule) {
    g_selfModule = selfModule;
    if (g_handler) return;
    g_handler = AddVectoredExceptionHandler(1 /* first */, CrashHandler);
}
