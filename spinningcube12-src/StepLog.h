// StepLog: append-only step/exception log next to the running exe.
// Purpose: the sample fail-fasts (0xC0000409) before any event-log entry, so we
// record every milestone + the exact failing HRESULT here instead.
#pragma once

#include <cstdio>
#include <cstdarg>
#include <string>

inline void StepLog(const char* fmt, ...)
{
    FILE* f{};
    if (fopen_s(&f, "sc_log.txt", "ab") != 0 || !f) return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    fprintf(f, "[%02u:%02u:%02u.%03u][tid %lu] ",
            st.wHour, st.wMinute, st.wSecond, st.wMilliseconds,
            (unsigned long)GetCurrentThreadId());
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}
