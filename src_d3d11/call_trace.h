// Correlation trace: a fixed-size ring buffer that records the sequence of hooked
// calls so that, when a crash happens elsewhere, the crash recorder can print the
// exact tail of proxy activity and the fault can be tied to a specific API call.
//
// Constraints:
//   * writes happen on the hot path, so entries are pre-allocated char blocks and
//     no heap allocation ever occurs
//   * order is guaranteed by a monotonic counter; concurrent writers may grab
//     slots out of order, which is acceptable for correlation purposes
//   * the crash handler only *reads* the buffer, never writes

#pragma once

// Records one trace entry. fmt may not contain '\n'.
void TraceCall(const char* fmt, ...);

// Highest sequence number handed out so far.
unsigned long TraceCurrentSeq();

// Dumps the newest `count` entries through `append(text)` (called with NUL-terminated
// strings, one call per entry or per header line, matching the crash recorder style).
typedef void (*TraceAppendFn)(const char* text);
void TraceDumpRecent(TraceAppendFn append, unsigned count);
