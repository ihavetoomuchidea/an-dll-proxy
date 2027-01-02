// ACE babysitter: watches for the ACE-Service64 process appearing after the game
// launches, waits DELAY seconds for it to finish its init/scan, then kills it. The goal:
// verify whether the engine survives once ACE service is gone (proving ACE was the
// killer), without touching files (so the engine's own ACE check at launch still passes).
//
// Usage:  ace_babysitter.exe [delay_seconds]   (default 8)
#include <windows.h>
#include <tlhelp32.h>
#include <cstdio>

static void Logf(const char* fmt, ...) {
    FILE* f = nullptr;
    _wfopen_s(&f, L"ace_babysitter.log", L"a");
    if (!f) return;
    va_list a; va_start(a, fmt);
    vfprintf(f, fmt, a);
    fputc('\n', f);
    fflush(f);
    fclose(f);
    va_end(a);
}

static DWORD FindProcess(const wchar_t* name) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe = { sizeof(pe) };
    if (Process32FirstW(snap, &pe)) {
        do {
            if (wcscmp(pe.szExeFile, name) == 0) { CloseHandle(snap); return pe.th32ProcessID; }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return 0;
}

static bool KillPid(DWORD pid) {
    HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
    if (!h) return false;
    TerminateProcess(h, 1);
    WaitForSingleObject(h, 5000);
    CloseHandle(h);
    return true;
}

int wmain(int argc, wchar_t** argv) {
    int delay = 8;
    if (argc > 1) delay = _wtoi(argv[1]);
    if (delay < 2) delay = 2;

    Logf("=== ace_babysitter start (delay=%d) ===", delay);
    Logf("waiting for ACE-Service64.exe to appear ...");

    DWORD acePid = 0;
    DWORD ticks = 0;
    while (!acePid && ticks < 60000) {
        acePid = FindProcess(L"ACE-Service64.exe");
        if (!acePid) acePid = FindProcess(L"ACE-BASE.sys");
        if (!acePid) acePid = FindProcess(L"SGuard64.exe");
        if (acePid) break;
        Sleep(500);
        ticks += 500;
    }

    if (!acePid) {
        Logf("ACE service never appeared within 60s - nothing to do");
        return 1;
    }
    Logf("ACE service found pid=%lu at t+%lus", acePid, ticks / 1000);
    Logf("sleeping %d seconds for its init/scan to complete ...", delay);
    Sleep(delay * 1000);

    if (!KillPid(acePid)) { Logf("kill FAILED"); return 2; }
    Logf("ACE service KILLED at t+%lus", (ticks + delay * 1000) / 1000);
    Logf("=== observe: does the engine continue past this point? ===");
    return 0;
}
