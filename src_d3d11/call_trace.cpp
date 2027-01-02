#include "call_trace.h"

#include <windows.h>
#include <cstdarg>
#include <cstdio>

namespace {

constexpr unsigned kRingSize = 128;
constexpr unsigned kTextSize = 256;

struct Entry {
    unsigned long seq;
    char text[kTextSize];
};

Entry g_ring[kRingSize] = {};
volatile unsigned long g_seq = 0;

}  // namespace

void TraceCall(const char* fmt, ...) {
    const unsigned long seq = InterlockedIncrement(&g_seq);
    Entry& e = g_ring[seq % kRingSize];
    e.seq = seq;

    va_list args;
    va_start(args, fmt);
    _vsnprintf_s(e.text, sizeof(e.text), _TRUNCATE, fmt, args);
    va_end(args);
}

unsigned long TraceCurrentSeq() { return g_seq; }

void TraceDumpRecent(TraceAppendFn append, unsigned count) {
    if (!append || g_seq == 0) return;
    if (count > kRingSize) count = kRingSize;

    // Entries can be up to kTextSize-1 characters, so the line buffer must be able to
    // hold the sequence number plus a full entry. A too-small buffer here would corrupt
    // the crash handler's own stack - exactly when evidence matters most.
    char line[kTextSize + 32];
    wsprintfA(line, "recent proxy calls (newest last, seq up to %lu):\r\n", g_seq);
    append(line);

    unsigned long start = g_seq > count ? g_seq - count + 1 : 1;
    for (unsigned long s = start; s <= g_seq; ++s) {
        const Entry& e = g_ring[s % kRingSize];
        if (e.seq != s) {
            // Slot was overwritten by a racing writer; skip rather than print garbage.
            continue;
        }
        wsprintfA(line, "  %lu %s\r\n", s, e.text);
        append(line);
    }
}
