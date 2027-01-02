# d3d12 / D3D12Core feature-level downgrade proxy (x64)

A small proxy DLL meant to sit **next to a game's `.exe`** (or next to the Agility SDK DLL). It forwards calls to the real D3D12 DLL and clamps reported capabilities down toward **Direct3D 12 Feature Level 11_1**.

Goal: on GPUs/drivers that only support **D3D12 FL 11_1**, let games that *gate on checks* for 12.0/12.1 try the 11_1 path instead.

> **Important:** this cannot make hardware support features it doesn't have. If the game actually *uses* 12_0-only features/shader models, it may still crash or render incorrectly. The proxy only helps when the game can run on the 11_1 path but is blocked by checks.

## What it does

- Forwards exports to the real DLL:
  - `d3d12.dll` proxy -> loads system `C:\Windows\System32\d3d12.dll`
  - `D3D12Core.dll` proxy (Agility SDK) -> loads `D3D12Core_real.dll` from the same folder
- Wraps `D3D12CreateDevice`:
  - tries the level the game requested
  - if that fails and the request was > `11_1`, retries with `D3D_FEATURE_LEVEL_11_1`
- Hooks `ID3D12Device::CheckFeatureSupport` and clamps results (after calling the real function):
  - `D3D12_FEATURE_FEATURE_LEVELS`: caps `MaxSupportedFeatureLevel` to `11_1` (and can answer `11_1` as a fallback)
  - `D3D12_FEATURE_SHADER_MODEL`: caps to Shader Model `5.1` (fallback to `5.1` if the query fails)
  - `D3D12_FEATURE_D3D12_OPTIONS` / `OPTIONS1..13` (when available): conservatively downgrades tiers/flags (disables 12.x-only features)
- For features that fail / don't exist on the driver:
  - **Non-input capability structs**: zeroed out and `S_OK` returned ("empty" result) so games that ignore HRESULT see "not supported".
  - **Input-dependent features** (format support, multisample quality, format info, etc.): real failure is passed through (no fake data).
- Writes a log next to the DLL: `d3d12_proxy.log` (shows requested FL and feature queries). Use it to see what the game asked for.

## Build (GitHub Actions)

This repo is set up to build on GitHub Actions (Windows, MSVC, x64).

1. Push this folder to a GitHub repository.
2. Open the **Actions** tab and run the `Build d3d12 proxy (x64)` workflow (or wait for the push build).
3. Download the `d3d12-proxy-x64` artifact. It contains:
   - `d3d12.dll` – proxy for normal DX12 games
   - `D3D12Core.dll` – proxy for Agility SDK games
   - `d3d12_launcher.exe` – GUI launcher with the proxy bundled
   - `d3d12_spin_cube.exe` – small FL 11_1 test app

### Build locally (optional)

With Visual Studio (x64 Developer Command Prompt):

```bat
cmake -S . -B build -G "NMake Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

The output will be `build\d3d12.dll`.

## Install / use

### A) Launcher (recommended – no copying into the game folder)
Keep `d3d12_launcher.exe` and `d3d12.dll` in the **same folder** (they come together in the artifact).

1. Run `d3d12_launcher.exe`.
2. Pick the game's `.exe` (Browse, drag & drop, or command line: `d3d12_launcher.exe "C:\path\game.exe" [game args]`).
3. Click **Launch with proxy**.

The launcher starts the game suspended, injects the bundled `d3d12.dll` into it before the game's imports are resolved, then resumes it. The game binds to the proxy even if it already has its own `d3d12.dll`, and you don't have to touch the game's files. Optional **Copy d3d12.dll next to exe** button does the classic local-file install if you prefer that.

Logs: `d3d12_launcher.log` and `d3d12_proxy.log` next to `d3d12.dll`.

### B) Normal DX12 games (system d3d12.dll, manual)
1. Make sure the game is **64-bit** (this build targets x64).
2. Copy `d3d12.dll` (from the artifact) into the same folder as the game's main `.exe`.
3. Launch the game.
4. Check `d3d12_proxy.log` in that same folder to see what was queried/clamped.

Uninstall: delete the `d3d12.dll` you dropped in.

### C) Test with the spinning cube
Put `d3d12_spin_cube.exe` and `d3d12.dll` in the same folder and run the exe (or select it in the launcher). `d3d12_spin_cube.log` and `d3d12_proxy.log` should both appear; the proxy log confirms `D3D12CreateDevice` and `CheckFeatureSupport` were intercepted.

### D) Games using DirectX 12 Agility SDK (`D3D12Core.dll`)
Agility SDK games ship a `D3D12Core.dll` (often in a `D3D12\` subfolder next to the exe). To hook them:

1. Find the game's `D3D12Core.dll`.
2. Rename the original to `D3D12Core_real.dll` (same folder).
3. Copy the proxy `D3D12Core.dll` (from the artifact) into that folder as `D3D12Core.dll`.
4. Launch the game and check `d3d12_proxy.log` in that folder.

Uninstall: delete the proxy `D3D12Core.dll` and rename `D3D12Core_real.dll` back.

## Notes / limitations

- **Hardware limit still applies.** If the game actually uses SM6 / real 12_0 features, it will crash or render wrong — no DLL can add hardware features.
- The capability clamp is intentionally conservative. Some games may need per-feature tweaks (the log will show which feature is being queried when it fails).
- Agility SDK: the proxy forwards `D3D12SDKVersion` and core exports, but if a game uses a newer/extra export not in `d3d12core.def`, it may fail to load — send the missing export name and I can add it.
- Some games/anti-cheat may block local DLL proxies. Use at your own risk.

## `d3d11.dll` proxy — the FL 11_1 / SM 5.1 path

There are two proxies here and they solve different problems:

| Proxy | File | What it does |
| --- | --- | --- |
| D3D12 | `d3d12.dll` / `D3D12Core.dll` | Forwards D3D12, clamps reported capabilities to FL 11_1 / SM 5.1, can force WARP |
| **D3D11** | **`d3d11.dll`** | Runs the D3D11 path at FL 11_1 / SM 5.1 and repairs the resource-creation calls that make `CreateUnorderedAccessView` fail |

If a game crashes inside `D3D11RHI` (for example `D3D11UAV.cpp`), it is running the D3D11 path
and never touches `d3d12.dll`. The D3D11 proxy is the one that can affect it.

### Install

#### Agility SDK games (Silver Palace, most current UE5 titles)

These games ship a `D3D12\` subfolder next to the executable containing the SDK payload:

```
Binaries\Win64\
    <Game>-Win64-Shipping.exe        exports D3D12SDKPath + D3D12SDKVersion
    D3D12\
        D3D12Core.dll                <- replace with the proxy
        D3D12Core_real.dll           <- the original, renamed
        d3d12SDKLayers.dll           <- debug layer, leave alone
```

The D3D12 loader reads the **data UINT** exported as `D3D12SDKVersion` from both the host
executable and `D3D12Core.dll` and refuses the core when they differ. The proxy therefore
exports that value as data (never as a function) and sets it to the host's own request in
`DllMain`, before any exported function can run. Verify with:

```powershell
powershell -ExecutionPolicy Bypass -File .\tools\dump-exports.ps1 "<game>\Binaries\Win64\D3D12\D3D12Core.dll"
powershell -ExecutionPolicy Bypass -File .\tools\dump-exports.ps1 "<game>\Binaries\Win64\<Game>-Win64-Shipping.exe"
```

Both must report a small `D3D12SDKVersion value` (e.g. 611), never a huge number.

#### Any other game

1. Copy `d3d11.dll` + `d3d11_proxy.ini` next to the game executable
   (UE5: `<Game>\Binaries\Win64\`).
2. Run the game. `d3d11_proxy.log` appears next to the DLL.
3. The proxy loads the real `System32\d3d11.dll` by full path and forwards all 51 of its
   exports (names and ordinals preserved), then intercepts the device vtable.

### What it repairs, and why it must happen at creation time

`D3D11_BIND_UNORDERED_ACCESS` and `D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS` are immutable
once a resource exists, so a view cannot make a resource UAV-capable afterwards. That is
exactly why the engine's `CreateUnorderedAccessView` returns a bare `E_INVALIDARG`. The proxy
patches the descriptor *before* the resource is created:

| Key | Default | Repair |
| --- | --- | --- |
| `D3D11InjectUavOnStructuredBuffers` | `1` | Adds `D3D11_BIND_UNORDERED_ACCESS` to structured buffers created without it |
| `D3D11FixRawViewStride` | `1` | `StructureByteStride=0` -> `4` + `ALLOW_RAW_VIEWS`, making a raw/structured UAV legal |
| `D3D11InjectUavOnTextures` | `0` | Adds UAV to textures whose format really supports typed UAVs (verified via `CheckFormatSupport` first) |

Whatever could not be repaired is reported as a verdict instead of a guess:

```
CreateUnorderedAccessView FAILED hr=0x80070057
    view desc: Format=0 ViewDimension=BUFFER
      Buffer: FirstElement=0 NumElements=1024 Flags=0x2 RAW
    resource: ID3D11Buffer
      ByteWidth=4096 Usage=DEFAULT BindFlags=0x8(SRV) CPUAccess=0x0 MiscFlags=0x40(STRUCTURED) StructureByteStride=4
    VERDICT: buffer was created without D3D11_BIND_UNORDERED_ACCESS. The flag cannot be
    added after creation; it must be injected in CreateBuffer.
```

### Buffer flag facts verified against a real driver

These were measured, not assumed, because getting them backwards produces exactly the
`E_INVALIDARG` this proxy exists to fix:

| Buffer | Result |
| --- | --- |
| `STRUCTURED` + `ALLOW_RAW_VIEWS` (0x60) | `CreateBuffer` fails with `E_INVALIDARG` - the two flags are mutually exclusive in D3D11 |
| `STRUCTURED` + `StructureByteStride=0` | `CreateBuffer` fails with `E_INVALIDARG` |
| `STRUCTURED` + stride 4 + `BIND_UNORDERED_ACCESS` | works; structured UAV creation succeeds |
| `ALLOW_RAW_VIEWS` + stride 0 + `BIND_UNORDERED_ACCESS` | buffer works; a raw UAV (`Flags=RAW`) still fails |

So a `STRUCTURED` buffer must never be given `ALLOW_RAW_VIEWS`, and its stride must be
non-zero. The proxy repairs the stride and injects the UAV bind flag, and strips a raw-view
flag when the caller combined the two.

### Format limits that no descriptor repair can fix

The second, unrelated cause of `CreateUnorderedAccessView` -> `E_INVALIDARG` is that the
driver does not support typed UAV views for the **view format**. The resource can be
perfectly legal (correct bind flags, no MSAA) and the call still fails.

Measured on Intel HD 5500 (Broadwell, driver 20.19.15.5171):

| Format | `CheckFormatSupport` | `TYPED_UNORDERED_ACCESS_VIEW` | UAV creation |
| --- | --- | --- | --- |
| 87 `B8G8R8A8_UNORM` | `0x31FEF3F3` | **no** | fails `0x80070057` |
| 90 `B8G8R8A8_TYPELESS` | `0x001210F0` | no | (typeless, checked via the typed view) |
| 28 `R8G8B8A8_UNORM` | `0x33FEF3F3` | yes | OK |
| 41 `R32_FLOAT` | `0x06F6F7FB` | yes | OK |

The same BGRA view succeeds on **WARP**, which supports typed UAVs for every format. So when
an engine insists on a BGRA UAV, the only working path on such a driver is
`ForceWARP=1`.

### Gotcha: ForceWARP must replace the adapter, not just the driver type

Engines usually enumerate adapters through DXGI and then call

```
D3D11CreateDevice(theirAdapter, D3D_DRIVER_TYPE_UNKNOWN, ...)
```

With an explicit adapter the driver type is ignored, so changing
`HARDWARE` -> `WARP` has no effect and the GPU is still used. `ForceWARP` therefore swaps the
adapter itself for the WARP adapter (`IDXGIFactory4::EnumWarpAdapter`) and leaves the driver
type at `UNKNOWN`. The log confirms which path was taken:

```
WARP adapter resolved: "Microsoft Basic Render Driver" VendorId=0x1414 DeviceId=0x008C
ForceWARP=1: replacing adapter ... with the WARP adapter
created: ... featureLevel=11_1 driverType=UNKNOWN
```

Note the shape of the failure: the engine queried `CheckFormatSupport(90)` many times but
never queried `87`. It assumed BGRA typed-UAV support instead of asking, so reporting the
truth would not have prevented it - the proxy cannot steer the engine away from that format.
That is why the proxy diagnoses this case explicitly instead of pretending to repair it.

The seven intercepted device slots are patched **in place** in the real vtable, with
`VirtualProtect` toggling the page protection around the write. This is deliberate: a private
copy requires knowing the vtable length, and `ID3D11Device`'s vtable is much longer than the
43 entries its C++ declaration shows (it also carries `ID3D11Device1..5` plus internal
entries - measured at >= 90 contiguous slots on Windows 11 26100). A truncated copy leaves
the tail pointing at heap garbage, so the first call to a slot past the copy jumps to an
invalid address and the process dies with `EXCEPTION_ACCESS_VIOLATION` far away from the
actual cause. Patching in place needs no length assumption.

### What cannot be substituted

Shader model is a driver capability. On hardware reporting `D3D_FEATURE_SHADER_MODEL = 5.1`
there is no software route to SM6 inside `d3d11.dll`; the only renderer with SM6 on such a
machine is WARP (`ForceWARP=1`), which runs on the CPU. The proxy logs these distinctions
instead of pretending otherwise.

## Runtime configuration (`d3d12_proxy.ini`)

The proxy reads `d3d12_proxy.ini` from the folder it was loaded from (the game exe folder).
If the file is absent it is created with default values on first run, so no rebuild is
needed to change behaviour. Every decision is written to `d3d12_proxy.log`.

| Key | Default | Meaning |
| --- | --- | --- |
| `LogLevel` | `1` | `0` hides per-query lines, `1` normal, `2` also dumps raw struct words |
| `ClampFeatureLevel` | `1` | Clamp `D3D12_FEATURE_FEATURE_LEVELS` output |
| `ClampShaderModel` | `1` | Clamp `D3D12_FEATURE_SHADER_MODEL` output |
| `ClampOptions` | `1` | Clamp `D3D12_OPTIONS` .. `D3D12_OPTIONS13` |
| `MaxFeatureLevel` | `11_1` | Highest feature level reported (`11_0`..`12_2`) |
| `MaxShaderModel` | `5_1` | Highest shader model reported (`5_1`..`6_8`) |
| `ZeroUnknownFeatures` | `1` | Rejected feature -> zeroed struct + `S_OK` |
| `FailUnknownFeatures` | `0` | Rejected feature -> surface the real `HRESULT` |
| `ForceDeviceCreateLevel` | `0` | Create the device at `DeviceCreateLevel` regardless of the request |
| `DeviceCreateLevel` | `11_1` | Feature level used when forcing |
| `DowngradeReportSuccess` | `1` | Return `S_OK` even if only a lower level could be created |
| `LogFormatSupport` | `0` | Log every `FORMAT_SUPPORT` probe with its `support1`/`support2` flags |
| `LogAllQueries` | `0` | Log forwarded queries too |
| `DisableDebugLayer` | `0` | Make `D3D12GetDebugInterface` report the SDK component missing, so the Agility SDK debug layer is never loaded |

### Reading the log

On the first call the proxy logs a hardware probe, which is ground truth and ignores all clamps:

```
HARDWARE PROBE: D3D12 FL 12_0 -> hr=0x887A0004 (not supported)
HARDWARE PROBE: D3D12 FL 11_1 -> hr=0x00000001 (supported)
HARDWARE PROBE RESULT: highest D3D12 feature level on this GPU = 11_1 (0xb100)
```

Then, if the game asked for more than the GPU can provide:

```
DEVICE DOWNGRADED: requested 12_0, actual 11_1. Engine-side features that require
the requested level (~SM6, mesh shaders, enhanced barriers) are NOT available.
```

That line means the engine owns a device weaker than it asked for. For engines whose
default path requires SM6 (UE5 D3D12 RHI, for example) this ends in a later failure,
typically in the D3D11 fallback, not in the proxy.

### Bisecting a misbehaving game

1. Set `LogFormatSupport=1` and `LogAllQueries=1`, run, keep `d3d12_proxy.log`.
2. Set `ClampOptions=0` (keep `ClampFeatureLevel`/`ClampShaderModel` on), run again.
3. Still broken with `ClampOptions=0`? Then the clamp is not the cause and the engine is
   simply running outside its supported hardware envelope.
4. Compare logs: the last `CheckFeatureSupport(...)` line before the crash is the feature
   the engine was deciding on.

## Files

- `src/dllmain.cpp` – exports, real DLL loading, `D3D12CreateDevice` wrapper, hardware probe, logging
- `src/device_hook.cpp` – vtable hook for `CheckFeatureSupport` + clamping
- `src/proxy_config.cpp`, `src/proxy_config.h` – `d3d12_proxy.ini` loader
- `src/extra_thunks.asm` – ABI-safe forwarders for extra system `d3d12.dll` exports
- `src/d3d12.def`, `src/d3d12core.def` – exported symbol names
- `src_launcher/launcher.cpp` – GUI launcher/injector
- `samples/spin_cube.cpp` – spinning cube test app
- `CMakeLists.txt` – build
- `.github/workflows/build.yml` – GitHub Actions build (x64)
