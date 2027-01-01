# d3d12 feature-level downgrade proxy (x64)

A small `d3d12.dll` proxy meant to sit **next to a game's `.exe`**. It forwards calls to the real system `d3d12.dll` and clamps reported capabilities down to something closer to **Direct3D 12 Feature Level 11_1**.

This is aimed at the case where your GPU/driver only supports **D3D12 FL 11_1** but a game insists on 12.0/12.1 during capability checks.

> **Important:** this cannot make hardware support features it doesn't have. If the game actually *uses* 12_0-only features/shader models, it may still crash or render incorrectly. The proxy only helps when the game can run on the 11_1 path but is blocked by checks.

## What it does

- Forwards D3D12 exports to the real `C:\Windows\System32\d3d12.dll`.
- Wraps `D3D12CreateDevice`:
  - tries the level the game requested
  - if that fails and the request was > `11_1`, retries with `D3D_FEATURE_LEVEL_11_1`
- Hooks `ID3D12Device::CheckFeatureSupport` and clamps results (after calling the real function):
  - `D3D12_FEATURE_FEATURE_LEVELS`: caps `MaxSupportedFeatureLevel` to `11_1`
  - `D3D12_FEATURE_SHADER_MODEL`: caps to Shader Model `5.1`
  - `D3D12_FEATURE_D3D12_OPTIONS` / `OPTIONS1..7`: conservatively downgrades reported capability tiers/flags (disables 12.x-only features)
- For features that don't exist on the driver:
  - **Output-only capability structs** (`OPTIONS*`, `SHADER_MODEL`, `ARCHITECTURE`, etc.): zeroed out and `S_OK` returned — an "empty" result.
  - `FEATURE_LEVELS`: if the real query fails, answers `11_1` when the caller's list includes it.
  - Input-dependent/unknown features: the real failure is passed through (no fake "supported" data).
- Writes a log next to the DLL: `d3d12_proxy.log` (shows requested FL and feature queries). Useful to see what the game asked for while it loads.

## Build (GitHub Actions)

This repo is set up to build on GitHub Actions (Windows, MSVC, x64).

1. Push this folder to a GitHub repository.
2. Open the **Actions** tab and run the `Build d3d12 proxy (x64)` workflow (or wait for the push build).
3. Download the `d3d12-proxy-x64` artifact. It contains `d3d12.dll`.

### Build locally (optional)

With Visual Studio (x64 Developer Command Prompt):

```bat
cmake -S . -B build -G "NMake Makefiles" -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
```

The output will be `build\d3d12.dll`.

## Install / use

1. Make sure the game is **64-bit** (this build targets x64).
2. Copy `d3d12.dll` into the same folder as the game's main `.exe`.
3. Launch the game.
4. Check `d3d12_proxy.log` in that same folder to see what was queried/clamped.

To uninstall, just delete the `d3d12.dll` you dropped in.

## Notes / limitations

- **Only D3D12** is proxied. If the game uses `d3d12core.dll`/Agility SDK in a way that bypasses this, or checks via DXGI in unusual ways, more work may be needed.
- The capability clamp is intentionally conservative. Some games may need specific tweaks (the log will show which feature is being queried when it fails).
- If your hardware is truly below FL 11_1, or the game requires SM6/real 12_0 features, this won't be enough.
- Use at your own risk; anti-cheat protected games may not like local DLL proxies.

## Files

- `src/dllmain.cpp` – exports, real DLL loading, `D3D12CreateDevice` wrapper, logging
- `src/device_hook.cpp` – vtable hook for `CheckFeatureSupport` + clamping
- `src/d3d12.def` – exported symbol names
- `CMakeLists.txt` – build
- `.github/workflows/build.yml` – GitHub Actions build (x64)
