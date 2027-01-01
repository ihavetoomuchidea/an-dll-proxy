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

## Files

- `src/dllmain.cpp` – exports, real DLL loading, `D3D12CreateDevice` wrapper, logging
- `src/device_hook.cpp` – vtable hook for `CheckFeatureSupport` + clamping
- `src/extra_thunks.asm` – ABI-safe forwarders for extra system `d3d12.dll` exports
- `src/d3d12.def`, `src/d3d12core.def` – exported symbol names
- `src_launcher/launcher.cpp` – GUI launcher/injector
- `samples/spin_cube.cpp` – spinning cube test app
- `CMakeLists.txt` – build
- `.github/workflows/build.yml` – GitHub Actions build (x64)
