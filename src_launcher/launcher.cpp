// d3d12_launcher.exe - picks a game exe and injects the bundled d3d12.dll proxy
// into it before its imports are resolved, bypassing any DLL search order issues.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlwapi.h>

#include <cstdio>
#include <cstdarg>
#include <string>
#include <vector>

#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "shlwapi.lib")

#define IDC_EDIT_EXE   100
#define IDC_BTN_BROWSE 101
#define IDC_EDIT_ARGS  102
#define IDC_BTN_LAUNCH 103
#define IDC_BTN_COPY   104
#define IDC_STATUS     105

static HWND g_hwndEditExe = nullptr;
static HWND g_hwndEditArgs = nullptr;
static HWND g_hwndStatus = nullptr;
static std::wstring g_proxyPath;
static std::wstring g_logPath;

static void Logf(const wchar_t* fmt, ...) {
    if (g_logPath.empty()) return;
    FILE* f = nullptr;
    if (_wfopen_s(&f, g_logPath.c_str(), L"a") != 0 || !f) return;
    SYSTEMTIME st{};
    GetLocalTime(&st);
    fwprintf(f, L"[%02u:%02u:%02u.%03u] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    va_list ap;
    va_start(ap, fmt);
    vfwprintf(f, fmt, ap);
    va_end(ap);
    fwprintf(f, L"\n");
    fclose(f);
}

static void SetStatus(const wchar_t* text) {
    if (g_hwndStatus) SetWindowTextW(g_hwndStatus, text);
    Logf(L"%ls", text);
}

static std::wstring GetDirOfModule(HMODULE mod) {
    wchar_t buf[MAX_PATH] = {};
    DWORD n = GetModuleFileNameW(mod, buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return L"";
    for (DWORD i = n; i > 0; --i) {
        if (buf[i - 1] == L'\\' || buf[i - 1] == L'/') {
            buf[i] = L'\0';
            return buf;
        }
    }
    return L"";
}

static bool IsOurProxy(const std::wstring& path) {
    if (path.empty() || !PathFileExistsW(path.c_str())) return false;
    HMODULE h = LoadLibraryW(path.c_str());
    if (!h) return false;
    typedef UINT(WINAPI* PFN)();
    auto fn = reinterpret_cast<PFN>(GetProcAddress(h, "D3D12ProxyVersion"));
    bool ok = fn && fn() == 1;
    FreeLibrary(h);
    return ok;
}

// Read the PE machine type to avoid injecting a 64-bit DLL into a 32-bit game.
static bool IsX64Exe(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    IMAGE_DOS_HEADER dos{};
    DWORD read = 0;
    bool ok = ReadFile(h, &dos, sizeof(dos), &read, nullptr)
        && read == sizeof(dos)
        && dos.e_magic == IMAGE_DOS_SIGNATURE
        && dos.e_lfanew > 0
        && dos.e_lfanew < 0x1000;
    if (ok) {
        IMAGE_NT_HEADERS64 nt{};
        LARGE_INTEGER off{};
        off.QuadPart = dos.e_lfanew;
        ok = SetFilePointerEx(h, off, nullptr, FILE_BEGIN)
          && ReadFile(h, &nt, sizeof(nt), &read, nullptr)
          && read == sizeof(nt)
          && nt.Signature == IMAGE_NT_SIGNATURE
          && nt.FileHeader.Machine == IMAGE_FILE_MACHINE_AMD64;
    }
    CloseHandle(h);
    return ok;
}

static bool InjectDll(HANDLE hProcess, const std::wstring& dllPath, DWORD* outBase, DWORD* outErr) {
    SIZE_T bytes = (dllPath.size() + 1) * sizeof(wchar_t);
    void* remote = VirtualAllocEx(hProcess, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote) { *outErr = GetLastError(); return false; }

    SIZE_T written = 0;
    if (!WriteProcessMemory(hProcess, remote, dllPath.c_str(), bytes, &written) || written != bytes) {
        *outErr = GetLastError();
        VirtualFreeEx(hProcess, remote, 0, MEM_RELEASE);
        return false;
    }

    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    FARPROC loadW = GetProcAddress(k32, "LoadLibraryW");
    if (!loadW) { *outErr = GetLastError(); VirtualFreeEx(hProcess, remote, 0, MEM_RELEASE); return false; }

    HANDLE hThread = CreateRemoteThread(hProcess, nullptr, 0,
        reinterpret_cast<LPTHREAD_START_ROUTINE>(loadW), remote, 0, nullptr);
    if (!hThread) { *outErr = GetLastError(); VirtualFreeEx(hProcess, remote, 0, MEM_RELEASE); return false; }

    WaitForSingleObject(hThread, INFINITE);
    DWORD base = 0;
    GetExitCodeThread(hThread, &base);
    DWORD err = base ? 0 : GetLastError();
    CloseHandle(hThread);
    VirtualFreeEx(hProcess, remote, 0, MEM_RELEASE);

    *outBase = base;
    *outErr = err;
    return base != 0;
}

static bool LaunchWithProxy(const std::wstring& exe, const std::wstring& args, std::wstring* error) {
    auto fail = [&](const std::wstring& msg) -> bool {
        if (error) *error = msg;
        Logf(L"FAIL: %ls", msg.c_str());
        return false;
    };

    if (exe.empty() || !PathFileExistsW(exe.c_str())) return fail(L"Target executable not found.");
    if (!IsOurProxy(g_proxyPath)) return fail(L"d3d12.dll proxy missing or invalid next to the launcher.");
    if (!IsX64Exe(exe)) return fail(L"Target must be a 64-bit (x64) Windows executable.");

    // Build command line: "<exe>" <args>
    std::wstring cmd = L"\"" + exe + L"\"";
    if (!args.empty()) { cmd += L" "; cmd += args; }
    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(L'\0');

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    // CREATE_SUSPENDED: inject our d3d12.dll before the loader resolves the game's
    // static imports, so those imports bind to our proxy instead of System32's copy.
    if (!CreateProcessW(exe.c_str(), cmdBuf.data(), nullptr, nullptr, FALSE,
                        CREATE_SUSPENDED, nullptr, nullptr, &si, &pi)) {
        return fail(L"CreateProcess failed (err=" + std::to_wstring(GetLastError()) + L").");
    }

    DWORD base = 0, err = 0;
    bool injected = InjectDll(pi.hProcess, g_proxyPath, &base, &err);
    Logf(L"Target: %ls | Args: %ls | PID=%lu", exe.c_str(), args.c_str(), pi.dwProcessId);
    Logf(L"Inject %ls -> %s (base=0x%08X err=%lu)",
         g_proxyPath.c_str(), injected ? L"OK" : L"FAILED", base, err);

    if (!injected) {
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return fail(L"Injection failed (err=" + std::to_wstring(err) + L"). See d3d12_launcher.log.");
    }

    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    Logf(L"Resumed target. Proxy log: d3d12_proxy.log (next to d3d12.dll)");
    return true;
}

static bool CopyProxyNextTo(const std::wstring& exe) {
    wchar_t dir[MAX_PATH] = {};
    wcscpy_s(dir, exe.c_str());
    *PathFindFileNameW(dir) = L'\0';
    std::wstring dst = std::wstring(dir) + L"d3d12.dll";
    if (dst == g_proxyPath) return true;

    if (IsOurProxy(dst)) return true;

    if (PathFileExistsW(dst.c_str())) {
        int r = MessageBoxW(nullptr,
            (L"An existing d3d12.dll is next to the target.\nReplace it with the proxy?\n\n" + dst + L"\n\n(The old file will be renamed to d3d12.dll.bak)").c_str(),
            L"D3D12 Proxy Launcher", MB_YESNO | MB_ICONWARNING);
        if (r != IDYES) return false;
        std::wstring bak = dst + L".bak";
        DeleteFileW(bak.c_str());
        if (!MoveFileW(dst.c_str(), bak.c_str())) {
            Logf(L"Could not back up %ls (err=%lu)", dst.c_str(), GetLastError());
            return false;
        }
    }
    if (!CopyFileW(g_proxyPath.c_str(), dst.c_str(), FALSE)) {
        Logf(L"Copy failed: %ls -> %ls (err=%lu)", g_proxyPath.c_str(), dst.c_str(), GetLastError());
        return false;
    }
    Logf(L"Copied proxy to %ls", dst.c_str());
    return true;
}

static void BrowseForExe(HWND hwnd) {
    wchar_t cur[MAX_PATH] = {};
    GetWindowTextW(g_hwndEditExe, cur, MAX_PATH);

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd;
    ofn.lpstrFilter = L"Executables (*.exe)\0*.exe\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = cur;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER;
    ofn.lpstrTitle = L"Select game executable";
    if (GetOpenFileNameW(&ofn)) SetWindowTextW(g_hwndEditExe, cur);
}

static std::wstring GetEditText(HWND h) {
    int len = GetWindowTextLengthW(h);
    std::wstring s(static_cast<size_t>(len), L'\0');
    if (len > 0) GetWindowTextW(h, s.data(), len + 1);
    return s;
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        HFONT font = reinterpret_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
        auto add = [&](const wchar_t* cls, const wchar_t* text, DWORD style, int x, int y, int w, int h, int id) -> HWND {
            HWND c = CreateWindowExW(0, cls, text, style | WS_VISIBLE | WS_CHILD,
                x, y, w, h, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr, nullptr);
            if (c) SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(font), TRUE);
            return c;
        };

        add(L"Static", L"Game executable (.exe):", SS_LEFT, 16, 16, 200, 20, 0);
        g_hwndEditExe = add(L"Edit", L"", WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, 16, 38, 460, 24, IDC_EDIT_EXE);
        add(L"Button", L"Browse...", WS_TABSTOP, 486, 37, 110, 26, IDC_BTN_BROWSE);

        add(L"Static", L"Arguments (optional):", SS_LEFT, 16, 76, 200, 20, 0);
        g_hwndEditArgs = add(L"Edit", L"", WS_BORDER | WS_TABSTOP | ES_AUTOHSCROLL, 16, 98, 580, 24, IDC_EDIT_ARGS);

        add(L"Button", L"Launch with proxy", WS_TABSTOP | BS_DEFPUSHBUTTON, 16, 140, 180, 32, IDC_BTN_LAUNCH);
        add(L"Button", L"Copy d3d12.dll next to exe", WS_TABSTOP, 206, 140, 210, 32, IDC_BTN_COPY);

        g_hwndStatus = add(L"Static", L"", SS_LEFT, 16, 192, 580, 60, IDC_STATUS);
        SetStatus((L"Proxy DLL: " + g_proxyPath + L"\nDrop an .exe onto this window, pick one, or pass it on the command line.").c_str());

        DragAcceptFiles(hwnd, TRUE);
        return 0;
    }
    case WM_DROPFILES: {
        HDROP hDrop = reinterpret_cast<HDROP>(wParam);
        wchar_t path[MAX_PATH] = {};
        if (DragQueryFileW(hDrop, 0, path, MAX_PATH) > 0) SetWindowTextW(g_hwndEditExe, path);
        DragFinish(hDrop);
        return 0;
    }
    case WM_COMMAND: {
        int id = LOWORD(wParam);
        if (id == IDC_BTN_BROWSE) BrowseForExe(hwnd);
        else if (id == IDC_BTN_LAUNCH || id == IDOK) {
            std::wstring exe = GetEditText(g_hwndEditExe);
            std::wstring args = GetEditText(g_hwndEditArgs);
            std::wstring err;
            if (LaunchWithProxy(exe, args, &err)) {
                SetStatus((L"Launched: " + exe + L"\nCheck d3d12_proxy.log next to d3d12.dll.").c_str());
            } else {
                SetStatus(err.c_str());
                MessageBoxW(hwnd, err.c_str(), L"Launch failed", MB_OK | MB_ICONERROR);
            }
        } else if (id == IDC_BTN_COPY) {
            std::wstring exe = GetEditText(g_hwndEditExe);
            if (exe.empty() || !PathFileExistsW(exe.c_str())) {
                MessageBoxW(hwnd, L"Select a valid executable first.", L"Copy proxy", MB_OK | MB_ICONWARNING);
            } else if (CopyProxyNextTo(exe)) {
                SetStatus((L"Proxy is now next to: " + exe).c_str());
            } else {
                SetStatus(L"Copy cancelled or failed. See d3d12_launcher.log.");
            }
        } else if (id == IDCANCEL) {
            DestroyWindow(hwnd);
        }
        return 0;
    }
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR lpCmdLine, int nCmdShow) {
    std::wstring baseDir = GetDirOfModule(nullptr);
    g_proxyPath = baseDir + L"d3d12.dll";
    g_logPath = baseDir + L"d3d12_launcher.log";
    Logf(L"=== d3d12 launcher start === proxy=%ls", g_proxyPath.c_str());

    // Command line mode: d3d12_launcher.exe "game.exe" [args...]
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argc > 1) {
        std::wstring exe = argv[1];
        std::wstring args;
        for (int i = 2; i < argc; ++i) {
            if (i > 2) args += L" ";
            args += argv[i];
        }
        LocalFree(argv);
        std::wstring err;
        if (!LaunchWithProxy(exe, args, &err)) {
            MessageBoxW(nullptr, err.c_str(), L"D3D12 Proxy Launcher", MB_OK | MB_ICONERROR);
            return 1;
        }
        return 0;
    }
    if (argv) LocalFree(argv);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = L"D3D12ProxyLauncher";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"D3D12 Proxy Launcher (FL 11_1)",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 640, 280, nullptr, nullptr, hInst, nullptr);
    if (!hwnd) {
        MessageBoxW(nullptr, L"Could not create launcher window.", L"Error", MB_OK | MB_ICONERROR);
        return 1;
    }
    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}
