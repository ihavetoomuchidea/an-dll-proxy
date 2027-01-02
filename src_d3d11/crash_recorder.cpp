#include "crash_recorder.h"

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

    // Walk the stack. RtlCaptureStackBackTrace is in ntdll and allocation-free.
    typedef USHORT(WINAPI* PFN_CaptureStackBackTrace)(ULONG, ULONG, PVOID*, PULONG);
    static PFN_CaptureStackBackTrace capture = nullptr;
    if (!capture) {
        HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
        if (ntdll) capture = (PFN_CaptureStackBackTrace)(void*)GetProcAddress(ntdll, "RtlCaptureStackBackTrace");
    }

    Append("stack:\r\n");
    if (capture) {
        void* frames[48] = {};
        USHORT count = capture(0, 48, frames, nullptr);
        for (USHORT i = 0; i < count; ++i) {
            if (!frames[i]) continue;
            DescribeAddress((ULONG_PTR)frames[i], frame, sizeof(frame));
            wsprintfA(line, "  [%02u] %s", (unsigned)i, frame);
            Append(line);
            Append("\r\n");
        }
        if (count == 0) Append("  (empty)\r\n");
    } else {
        Append("  (RtlCaptureStackBackTrace unavailable)\r\n");
    }

    Append("=== END CRASH RECORDER ===\r\n");

    // Let the engine's and the publisher SDK's handlers run unchanged.
    return EXCEPTION_CONTINUE_SEARCH;
}

void InstallCrashRecorder(HMODULE selfModule) {
    g_selfModule = selfModule;
    if (g_handler) return;
    g_handler = AddVectoredExceptionHandler(1 /* first */, CrashHandler);
}
