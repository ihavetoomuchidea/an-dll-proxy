// Lightweight in-process crash recorder.
//
// Why this exists: this game ships a publisher SDK that installs its own vectored exception
// handler, so an access violation never reaches Windows Error Reporting and never produces a
// UE crash directory. Without a callstack every remaining failure is guesswork.
//
// This handler is registered with priority 1 (called before the SDK's handler), records the
// faulting address, the accessed address, and a resolved callstack, then returns
// EXCEPTION_CONTINUE_SEARCH so the SDK and the engine still handle the crash exactly as
// before. It never swallows an exception and never changes control flow.
//
// Constraints that shaped the implementation:
//   * no CRT locks and no heap allocation while crashing (a deadlock or a second fault would
//     destroy the very evidence we are collecting), so the log handle is opened once and
//     written with WriteFile
//   * re-entrancy is blocked with an interlocked flag
//   * module names are resolved with GetModuleHandleExW FROM_ADDRESS, which touches only
//     loader data that is already initialised

#pragma once
#include <windows.h>

// Registers the handler. Safe to call from DllMain: no file I/O happens here.
void InstallCrashRecorder(HMODULE selfModule);

// Opens the crash log next to the proxy DLL (or in %LOCALAPPDATA% when that is read-only).
// Called from EnsureInit, i.e. outside the loader lock.
void OpenCrashLog();
