#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cwchar>
#include <cstdlib>
#include <mutex>

#include "proxy_config.h"

void Log(const char* fmt, ...);

// Local copy of the feature-level name table: this file is shared by the d3d12 and the
// d3d11 proxy builds, so it must not depend on symbols only one of them provides.
static const char* ConfigFLName(D3D_FEATURE_LEVEL fl) {
    switch (fl) {
    case D3D_FEATURE_LEVEL_1_0_CORE: return "1_0_CORE";
    case D3D_FEATURE_LEVEL_9_1: return "9_1";
    case D3D_FEATURE_LEVEL_9_2: return "9_2";
    case D3D_FEATURE_LEVEL_9_3: return "9_3";
    case D3D_FEATURE_LEVEL_10_0: return "10_0";
    case D3D_FEATURE_LEVEL_10_1: return "10_1";
    case D3D_FEATURE_LEVEL_11_0: return "11_0";
    case D3D_FEATURE_LEVEL_11_1: return "11_1";
    case D3D_FEATURE_LEVEL_12_0: return "12_0";
    case D3D_FEATURE_LEVEL_12_1: return "12_1";
    case D3D_FEATURE_LEVEL_12_2: return "12_2";
    default: return "?";
    }
}

static std::mutex g_cfgMutex;
static ProxyConfig g_cfg;
static bool g_cfgLoaded = false;
static HMODULE g_selfModule = nullptr;
static wchar_t g_iniName[64] = L"d3d12_proxy.ini";

void ProxyConfigSetModule(HMODULE self) { g_selfModule = self; }

void ProxyConfigSetIniName(const wchar_t* iniName) {
    if (!iniName || !iniName[0]) return;
    std::lock_guard<std::mutex> lock(g_cfgMutex);
    if (g_cfgLoaded) return;  // too late, config already read
    wcsncpy_s(g_iniName, iniName, _TRUNCATE);
}

static void SelfDir(wchar_t* out, size_t count) {
    out[0] = L'\0';
    if (!g_selfModule || count == 0) return;
    DWORD n = GetModuleFileNameW(g_selfModule, out, (DWORD)count);
    if (n == 0 || n >= count) { out[0] = L'\0'; return; }
    for (DWORD i = n; i > 0; --i) {
        if (out[i - 1] == L'\\' || out[i - 1] == L'/') { out[i] = L'\0'; return; }
    }
    out[0] = L'\0';
}

D3D_FEATURE_LEVEL ParseFeatureLevel(const wchar_t* s, D3D_FEATURE_LEVEL fallback) {
    if (!s || !s[0]) return fallback;
    static const struct { const wchar_t* name; D3D_FEATURE_LEVEL v; } kMap[] = {
        { L"11_0", D3D_FEATURE_LEVEL_11_0 },
        { L"11_1", D3D_FEATURE_LEVEL_11_1 },
        { L"12_0", D3D_FEATURE_LEVEL_12_0 },
        { L"12_1", D3D_FEATURE_LEVEL_12_1 },
        { L"12_2", D3D_FEATURE_LEVEL_12_2 },
        { L"10_0", D3D_FEATURE_LEVEL_10_0 },
        { L"10_1", D3D_FEATURE_LEVEL_10_1 },
    };
    for (const auto& e : kMap) {
        if (_wcsicmp(s, e.name) == 0) return e.v;
    }
    // Allow hex/numeric input like "0xb100".
    wchar_t* end = nullptr;
    unsigned long v = wcstoul(s, &end, 0);
    if (end && end != s && v != 0) return (D3D_FEATURE_LEVEL)v;
    return fallback;
}

D3D_SHADER_MODEL ParseShaderModel(const wchar_t* s, D3D_SHADER_MODEL fallback) {
    if (!s || !s[0]) return fallback;
    static const struct { const wchar_t* name; D3D_SHADER_MODEL v; } kMap[] = {
        { L"5_1", D3D_SHADER_MODEL_5_1 },
        { L"6_0", D3D_SHADER_MODEL_6_0 },
        { L"6_1", D3D_SHADER_MODEL_6_1 },
        { L"6_2", D3D_SHADER_MODEL_6_2 },
        { L"6_3", D3D_SHADER_MODEL_6_3 },
        { L"6_4", D3D_SHADER_MODEL_6_4 },
        { L"6_5", D3D_SHADER_MODEL_6_5 },
        { L"6_6", D3D_SHADER_MODEL_6_6 },
        { L"6_7", D3D_SHADER_MODEL_6_7 },
        { L"6_8", D3D_SHADER_MODEL_6_8 },
    };
    for (const auto& e : kMap) {
        if (_wcsicmp(s, e.name) == 0) return e.v;
    }
    wchar_t* end = nullptr;
    unsigned long v = wcstoul(s, &end, 0);
    if (end && end != s && v != 0 && v <= 0xFF) return (D3D_SHADER_MODEL)v;
    return fallback;
}

static void WriteDefaultIni(const wchar_t* path) {
    // Only used when the ini is missing, so the user has something to edit.
    struct KV { const wchar_t* key; const wchar_t* val; };
    static const KV defaults[] = {
        { L"LogLevel",               L"1"    },
        { L"ClampFeatureLevel",      L"1"    },
        { L"ClampShaderModel",       L"1"    },
        { L"ClampOptions",           L"1"    },
        { L"MaxFeatureLevel",        L"11_1" },
        { L"MaxShaderModel",         L"5_1"  },
        { L"ZeroUnknownFeatures",    L"1"    },
        { L"FailUnknownFeatures",    L"0"    },
        { L"ForceDeviceCreateLevel", L"0"    },
        { L"DeviceCreateLevel",      L"11_1" },
        { L"DowngradeReportSuccess", L"1"    },
        { L"ForceWARP",              L"0"    },
        { L"DisableDebugLayer",      L"0"    },
        { L"LogFormatSupport",       L"0"    },
        { L"LogAllQueries",          L"0"    },
        { L"D3D11InjectUavOnStructuredBuffers", L"1" },
        { L"D3D11FixRawViewStride",             L"1" },
        { L"D3D11InjectUavOnTextures",          L"0" },
        { L"D3D11TranslateBgraUav",             L"1" },
        { L"D3D11DisableVtableHook",            L"0" },
{ L"UseD3D12On11",                      L"0" },
{ L"D3D11ExtraHooks",                   L"0" },
    };
    for (const auto& kv : defaults) {
        WritePrivateProfileStringW(L"d3d12_proxy", kv.key, kv.val, path);
    }
}

static void LoadFromIni(ProxyConfig& c, const wchar_t* path) {
    auto getInt = [&](const wchar_t* key, int def) {
        return (int)GetPrivateProfileIntW(L"d3d12_proxy", key, def, path);
    };
    auto getStr = [&](const wchar_t* key, const wchar_t* def, wchar_t* out, DWORD outCount) {
        out[0] = L'\0';
        GetPrivateProfileStringW(L"d3d12_proxy", key, def, out, outCount, path);
    };

    c.logLevel = getInt(L"LogLevel", c.logLevel);
    c.clampFeatureLevel = getInt(L"ClampFeatureLevel", c.clampFeatureLevel ? 1 : 0) != 0;
    c.clampShaderModel = getInt(L"ClampShaderModel", c.clampShaderModel ? 1 : 0) != 0;
    c.clampOptions = getInt(L"ClampOptions", c.clampOptions ? 1 : 0) != 0;
    c.zeroUnknownFeatures = getInt(L"ZeroUnknownFeatures", c.zeroUnknownFeatures ? 1 : 0) != 0;
    c.failUnknownFeatures = getInt(L"FailUnknownFeatures", c.failUnknownFeatures ? 1 : 0) != 0;
    c.forceDeviceCreateLevel = getInt(L"ForceDeviceCreateLevel", c.forceDeviceCreateLevel ? 1 : 0) != 0;
    c.downgradeReportSuccess = getInt(L"DowngradeReportSuccess", c.downgradeReportSuccess ? 1 : 0) != 0;
    c.forceWarp = getInt(L"ForceWARP", c.forceWarp ? 1 : 0) != 0;
    c.disableDebugLayer = getInt(L"DisableDebugLayer", c.disableDebugLayer ? 1 : 0) != 0;
c.useD3D12On11 = getInt(L"UseD3D12On11", c.useD3D12On11 ? 1 : 0) != 0;
c.d3d11ExtraHooks = getInt(L"D3D11ExtraHooks", c.d3d11ExtraHooks ? 1 : 0) != 0;
    c.logFormatSupport = getInt(L"LogFormatSupport", c.logFormatSupport ? 1 : 0) != 0;
    c.logAllQueries = getInt(L"LogAllQueries", c.logAllQueries ? 1 : 0) != 0;

    c.d3d11InjectUavOnStructuredBuffers =
        getInt(L"D3D11InjectUavOnStructuredBuffers", c.d3d11InjectUavOnStructuredBuffers ? 1 : 0) != 0;
    c.d3d11FixRawViewStride =
        getInt(L"D3D11FixRawViewStride", c.d3d11FixRawViewStride ? 1 : 0) != 0;
    c.d3d11InjectUavOnTextures =
        getInt(L"D3D11InjectUavOnTextures", c.d3d11InjectUavOnTextures ? 1 : 0) != 0;
    c.d3d11DisableVtableHook =
        getInt(L"D3D11DisableVtableHook", c.d3d11DisableVtableHook ? 1 : 0) != 0;
    c.d3d11TranslateBgraUav =
        getInt(L"D3D11TranslateBgraUav", c.d3d11TranslateBgraUav ? 1 : 0) != 0;
    c.aceQuiet = getInt(L"AceQuiet", c.aceQuiet);
    c.d3d11DisableDeviceWrapper = getInt(L"D3D11DisableDeviceWrapper", c.d3d11DisableDeviceWrapper);
    c.d3d11WrapperBypassFix = getInt(L"D3D11WrapperBypassFix", c.d3d11WrapperBypassFix);
    c.d3d11DisableMasquerade = getInt(L"D3D11DisableMasquerade", c.d3d11DisableMasquerade);
    c.d3d11InjectUavBit = getInt(L"D3D11InjectUavBit", c.d3d11InjectUavBit);

    wchar_t buf[MAX_PATH] = {};
    getStr(L"MaxFeatureLevel", L"11_1", buf, MAX_PATH);
    c.maxFeatureLevel = ParseFeatureLevel(buf, c.maxFeatureLevel);
    getStr(L"MaxShaderModel", L"5_1", buf, MAX_PATH);
    c.maxShaderModel = ParseShaderModel(buf, c.maxShaderModel);
    getStr(L"DeviceCreateLevel", L"11_1", buf, MAX_PATH);
    c.deviceCreateLevel = ParseFeatureLevel(buf, c.deviceCreateLevel);

    if (c.zeroUnknownFeatures && c.failUnknownFeatures) {
        // Both set is contradictory; zeroing is the historically-tested path.
        c.failUnknownFeatures = false;
        Log("CONFIG: ZeroUnknownFeatures and FailUnknownFeatures both set; using ZeroUnknownFeatures");
    }
}

static void LoadLocked() {
    if (g_cfgLoaded) return;
    g_cfgLoaded = true;

    wchar_t dir[MAX_PATH] = {};
    SelfDir(dir, MAX_PATH);

    wchar_t iniPath[MAX_PATH] = {};
    if (dir[0]) {
        wcsncat_s(iniPath, dir, _TRUNCATE);
        wcsncat_s(iniPath, g_iniName, _TRUNCATE);
    }

    if (iniPath[0] && GetFileAttributesW(iniPath) != INVALID_FILE_ATTRIBUTES) {
        LoadFromIni(g_cfg, iniPath);
        wcsncat_s(g_cfg.sourcePath, iniPath, _TRUNCATE);
        g_cfg.loadedFromFile = true;
        Log("CONFIG loaded from: %ls", iniPath);
    } else {
        Log("CONFIG: no ini found next to proxy (using built-in defaults)");
        if (iniPath[0]) {
            // Creating it makes tuning possible without a rebuild next run.
            WriteDefaultIni(iniPath);
            if (GetFileAttributesW(iniPath) != INVALID_FILE_ATTRIBUTES) {
                wcsncat_s(g_cfg.sourcePath, iniPath, _TRUNCATE);
                Log("CONFIG: wrote default ini -> %ls", iniPath);
            }
        }
    }

    Log("CONFIG: LogLevel=%d ClampFeatureLevel=%d ClampShaderModel=%d ClampOptions=%d MaxFL=%s MaxSM=0x%X "
        "ZeroUnknown=%d FailUnknown=%d ForceDeviceFL=%d DeviceFL=%s DowngradeOK=%d ForceWARP=%d LogFormatSupport=%d LogAllQueries=%d",
        g_cfg.logLevel,
        (int)g_cfg.clampFeatureLevel, (int)g_cfg.clampShaderModel, (int)g_cfg.clampOptions,
        ConfigFLName(g_cfg.maxFeatureLevel), (unsigned)g_cfg.maxShaderModel,
        (int)g_cfg.zeroUnknownFeatures, (int)g_cfg.failUnknownFeatures,
        (int)g_cfg.forceDeviceCreateLevel, ConfigFLName(g_cfg.deviceCreateLevel),
        (int)g_cfg.downgradeReportSuccess, (int)g_cfg.forceWarp,
        (int)g_cfg.logFormatSupport, (int)g_cfg.logAllQueries);
}

const ProxyConfig& Cfg() {
    std::lock_guard<std::mutex> lock(g_cfgMutex);
    LoadLocked();
    return g_cfg;
}
