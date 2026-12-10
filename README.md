English | [简体中文](README.zh-Hans.md)

<p align="center">
  <img src="docs/logo.svg" width="96" height="96" alt="Glow Logo">
</p>

# Glow

Per-observer entity outline mod for **Minecraft Bedrock `1.26.60`** (`1.26.60.05` Windows Client / `1.26.60.06` BDS Server) on **LeviLamina `>=26.60.8 <26.61.0`**.

---

## Showcase

| Multi-Color Dark Edge | Dark Edge + Outer Halo | Through-Wall Silhouettes |
| :---: | :---: | :---: |
| ![Per-Observer Dual-Color Silhouettes](docs/showcase/outline-overview.png) | ![Dark Edge + Outer Halo](docs/showcase/outline-halo.png) | ![Through-Wall Silhouettes](docs/showcase/outline-through-wall.png) |

| 32 Targets Simultaneous | Complex Animated Mesh (Warden) | AreaEffectCloud & Spawner Drops |
| :---: | :---: | :---: |
| ![32 Simultaneous Targets](docs/showcase/outline-32-targets.png) | ![Warden Horn Silhouette](docs/showcase/outline-warden.png) | ![Native Particle Outlines](docs/showcase/outline-particles.png) |

---

## Installation

- **BDS Server (`lip`)**:
  ```powershell
  lip install github.com/wltbal7/Glow
  ```
- **Windows Client (`LeviLauncher`)**: Install `github.com/wltbal7/Glow` directly from LeviLauncher (requires LeviLamina `>=26.60.8 <26.61.0`).
- **Manual Release ZIP**: Download the matching archive from [GitHub Releases](https://github.com/wltbal7/Glow/releases) (`Glow-26.60-server-win-x64.zip` for server, `Glow-26.60-client-win-x64.zip` for client) and extract its `Glow/` folder into `mods/`.

---

## Key Features

- **Per-Observer Visibility Isolation**: Player A sees their own marked outlines and colors without affecting Player B or uninvolved observers.
- **Entity Tag Auto-Glow Rules (`/glow rule`)**: Automatically outline entities matching any scoreboard/entity tag, with viewer-specific or global rules stored in SQLite (`schema v3`).
- **RenderDragon D3D12 `1×` Mask + 8×8 Tile Pipeline**: Offscreen non-MSAA coverage capture avoids world-block/UI pollution, supports up to `254` concurrent targets (`32` default), preserves depth ordering between overlapping outlines, renders cleanly behind opaque blocks, and captures `Warden`, `AreaEffectCloud` particle quads, `Lightning`, and `OminousItemSpawner` display items.
- **Client Local Style Customization (`/glowstyle`)**: Override `darkEdge` / `halo`, scale outline width (`0.5..2.0`, using dedicated wide composite shader permutations), and tune `haloIntensity` (`0.0..2.0`) locally with atomic persistence to `mods/Glow/config/client_style.json`.
- **SQLite Persistence & Ordered Delta Sync**: Stores marks, tag rules, and settings under `<world>/glow/state.sqlite3`, syncing cleanly across hot rejoins, chunk unloads, and world reloads.
- **Versioned Native C API (`glowGetApiV1`)**: Exposes a stable C ABI in [`include/glow/api_v1.h`](include/glow/api_v1.h) for companion LeviLamina mods.

---

## Commands

### Server / Host Commands (`/glow`, requires `GameDirectors` / OP)

- **Explicit entity marks**:
  - `/glow set <targets> <color> players <observers>`
  - `/glow clear <targets> players <observers>`
- **Entity Tag auto-glow rules** (explicit marks override viewer rules; viewer rules override global rules; multiple matching tags resolve in lexicographical tag order):
  - `/glow rule set <tag> <color> [players <observers>]`
  - `/glow rule clear <tag> [players <observers>]`
  - `/glow rule list`
- **World rendering settings**:
  - `/glow config darkEdge on|off` *(default: `on`)*
  - `/glow config halo on|off` *(default: `off`)*
  - `/glow config maxTargets <count>` *(`1..254`, default: `32`)*

Supported `<color>` formats:
- 6-digit hex strings: quoted `"#RRGGBB"`, `0xRRGGBB` / `0XRRGGBB`, or bare `RRGGBB`
- 30 case-insensitive named colors: `aqua`, `black`, `blue`, `brown`, `cyan`, `dark_aqua`, `dark_blue`, `dark_gray`, `dark_green`, `dark_grey`, `dark_purple`, `dark_red`, `gold`, `gray`, `green`, `grey`, `light_purple`, `lime`, `magenta`, `maroon`, `navy`, `olive`, `orange`, `pink`, `purple`, `red`, `silver`, `teal`, `white`, `yellow`

### Client Local Commands (`/glowstyle`, permission `Any`)

Persists to `mods/Glow/config/client_style.json`:

- `/glowstyle` or `/glowstyle show` — display active local style settings
- `/glowstyle width <0.5..2.0>` — scale outline stroke thickness *(default: `1.0`)*
- `/glowstyle halo_intensity <0.0..2.0>` — adjust outer halo glow multiplier *(default: `1.0`)*
- `/glowstyle dark_edge <auto|on|off>` — follow world setting (`auto`) or force `on`/`off` locally
- `/glowstyle halo <auto|on|off>` — follow world setting (`auto`) or force `on`/`off` locally
- `/glowstyle reload` — reload `client_style.json` from disk
- `/glowstyle reset` — reset local style overrides back to defaults

---

## Public C API Quickstart (`glow/api_v1.h`)

`Glow.dll` exports `GlowApiV1 const* glowGetApiV1(void)`. See the complete guide in [`docs/c-api.md`](docs/c-api.md).

```c
#include "glow/api_v1.h"
#include <Windows.h>

GlowApiV1 const* api = NULL;
if (HMODULE dll = GetModuleHandleW(L"Glow.dll")) {
    auto* getApi = (GlowApiV1 const* (*)(void))GetProcAddress(dll, "glowGetApiV1");
    GlowApiV1 const* candidate = getApi ? getApi() : NULL;
    if (candidate && candidate->version == 1 && candidate->size >= sizeof(GlowApiV1)) {
        api = candidate;
    }
}

GlowContextV1 ctx = {0};
if (api && api->get_context(&ctx) == GLOW_OK && (ctx.capabilities & GLOW_CAP_LOCAL_WRITE)) {
    GlowPlayerKeyV1 viewer = {viewerUuidA, viewerUuidB};
    GlowTargetKeyV1 target = {GLOW_TARGET_ACTOR, 0, (uint64_t)actorUniqueRawId, 0};
    GlowRgbV1       gold   = {255, 170, 0};
    api->set_mark(viewer, target, gold);
}
```

- On authoritative hosts (`GLOW_ROLE_AUTHORITY`), call `set_mark`, `clear_mark`, and `get_mark` synchronously on the game thread.
- On remote clients (`GLOW_ROLE_REMOTE`), inspect `ctx.sync == GLOW_SYNC_READY` and mutate asynchronously with `request_set_mark` / `request_clear_mark` + `poll_result`.

---

## Architecture & Repository Layout

```text
include/glow/api_v1.h            Versioned public C API (glowGetApiV1 / GlowApiV1)
src/core/                        Pure C++20 domain logic (colors, nearest-N selection, sync codec, client style schema)
src/host/                        Authoritative SQLite v3 store (marks + tag_rules), RemovalJournal, commands, packet sync
src/mod/                         LeviLamina mod entry, native C API export, memory operators
src-server/                      Server-only runtime module
src-client/                      Client runtime, /glowstyle store, RenderDragon D3D12 hook & 1x outline pipeline
src-client/render/shaders/       6 HLSL files compiled into 13 SM 6.0 DXIL shaders in GlowShaderBytes.inc
tools/compile_shaders.ps1        Windows SDK dxc.exe shader compiler
tools/package.ps1                Deterministic client/server ZIP packager
docs/                            Logo SVG, LeviMC showcase manifest + screenshots, C API documentation
tests/                           Offline unit tests, WARP/GPU D3D12 verification, live BeDD integration probe
```

---

## Reproducible Build & Verification

### 1. Compile Shaders

Requires Windows 10 SDK `dxc.exe`:

```powershell
powershell -ExecutionPolicy Bypass -File tools\compile_shaders.ps1
```

### 2. Build & Package (Server / Client)

```powershell
# Server build
xmake f -y -p windows -a x64 -m release --toolchain=clang-cl --target_type=server
xmake -y
powershell -ExecutionPolicy Bypass -File tools\package.ps1 -Platform server -BuildRoot . -OutputPath dist\Glow-26.60-server-win-x64.zip

# Client build
xmake f -y -p windows -a x64 -m release --toolchain=clang-cl --target_type=client
xmake -y
powershell -ExecutionPolicy Bypass -File tools\package.ps1 -Platform client -BuildRoot . -OutputPath dist\Glow-26.60-client-win-x64.zip
```

### 3. Standalone Offline Tests

From an x64 Native Tools (`vcvars64.bat`) prompt with `clang-cl` (`LLVM 22`):

```powershell
clang-cl /nologo /std:c++20 /O2 /W4 /WX /wd4100 /EHsc /Iinclude /Isrc tests\test_core_storage_sync.cpp src\core\ColorParser.cpp src\host\MarkStorage.cpp /Fe:tests\build\test_core_storage_sync.exe /link winsqlite3.lib
.\tests\build\test_core_storage_sync.exe

clang-cl /nologo /std:c++20 /O2 /W4 /WX /wd4100 /EHsc /Iinclude /Isrc /Isrc-client tests\test_d3d12_mask.cpp src-client\render\GlowMaskPass.cpp /Fe:tests\build\test_d3d12_mask.exe /link d3d12.lib dxgi.lib d3dcompiler.lib
.\tests\build\test_d3d12_mask.exe
```

---

## Verification Ledger

| Area | Status | Recorded Evidence |
| --- | --- | --- |
| **v1.1.0 Dual Builds & Offline Tests** | Passed | Compiled server & client Release targets (`xmake` + `clang-cl` C++20, `LeviLamina 26.60.8` SDK) into `Glow-26.60-server-win-x64.zip` (`158,678` B) and `Glow-26.60-client-win-x64.zip` (`494,736` B); verified `glowGetApiV1` export, `/PDBALTPATH:Glow.pdb`, zero embedded local drive paths; compiled 13 DXIL shaders zero `-WX` warnings; passed `test_core_storage_sync.cpp` (colors, SQLite v2->v3 migration, `tag_rules`, `ClientStyleConfig` JSON, journal recovery, sync codec) and `test_d3d12_mask.cpp` on **WARP** and **Hardware GPU** (including `widthScale` `0.5`/`2.0` wide & `haloIntensity` `0.0`/`1.0`/`2.0`). |
| **LeviLamina `26.60.14` Live Verification** | Passed (`v1.1.0`, BDS `1.26.60.06` <-> Client `1.26.60.05`) | Verified dual-side loading (`Glow: individual actor render hooks 0 0 held item 0`, `Glow registered client command /glowstyle`, `Glow received initial observer snapshot`), `/glow rule set glow_boss ff33cc` + tag auto-outline (`diff=2929`, `magenta=1085`), `/glowstyle width 2.0`, `halo on`, `halo_intensity 1.8`, `dark_edge on` (`diff=20805`, `magenta=2049`) with atomic persistence to `client_style.json`, `/glowstyle reset` + `reload`, rule clear (`magenta=0`), and clean BDS `stop` (`ExitCode 0`). |
| **Dedicated Server, Hot Rejoin & Public C API** | Passed (`v1.0.0`, BDS `1.26.60.06` <-> Client `1.26.60.05`) | Verified initial observer snapshot sync (`Glow observer synchronization started` / `Glow received initial observer snapshot`), hot-rejoin recovery after disconnect (`Client snapshot log count=2`), clean BDS `stop` (`ExitCode 0`), and `tests/api_probe/` (`GLOW_ROLE_AUTHORITY` synchronous read/write `LOCAL_PASS`; `GLOW_ROLE_REMOTE` observer isolation `wrongViewerDenied: true`, `REMOTE_OP_PASS`, and `GLOW_DENIED (7)` after `deop` `REMOTE_DEOP_PASS`). |
| **Live Rendering & Special Entities** | Passed (`v1.0.0`, `1280×720`) | Verified singleplayer (`01`–`18`: multi-color, occlusion, selective clear, 4 style permutations, bit-exact through-wall preservation `maxDelta=0`, armor/handheld dedup, slime/invisibility, first-person exclusion, third-person cape, 32-target cap, SQLite reload, `GlowPoseCheck`), multiplayer hex colors & long-distance chunk reload (`mp_01`–`mp_08`), and `Warden`, `AreaEffectCloud`, `Lightning`, and `OminousItemSpawner` (`sp_01`–`sp_13`; showcase stills in `docs/showcase/`). |
| **Performance (`2560×1440` Fancy & GPU Timestamps)** | Measured (`v1.0.0` Live + `v1.1.0` Offline GPU) | **Live `2560×1440` Fancy (`v1.0.0`, 32 skeletons, 8× scene MSAA / `1×` outline mask, `PresentMon` `15s` runs)**: `off` (`n=4`) **`311.67 FPS`** (`3.213 ms`, P95 `4.265 ms`, `GPUBusy 1.827 ms`); `line` (`n=2`) **`250.95 FPS`** (`+0.830 ms`); `darkEdge` (`n=2`) **`243.57 FPS`** (`+0.923 ms`); `halo` (`n=2`) **`230.79 FPS`** (`+1.218 ms`); `darkEdge + halo` (`n=2`) **`245.22 FPS`** (`+0.869 ms`).<br>**Offline `2560×1440` GPU Timestamps (`v1.1.0`, NVIDIA GeForce RTX 4060 Laptop GPU, `test_d3d12_mask.cpp`)**: `1 target (darkEdge)` median **`0.059 ms`** (`0.0594 ms`), `32 targets (line)` **`0.082 ms`**, `32 targets (darkEdge)` **`0.083 ms`**, `32 targets (halo)` **`0.097 ms`**, `32 targets (darkEdge + halo)` **`0.097 ms`**. |

---

## License

Licensed under the **GNU Lesser General Public License v3.0 (`LGPL-3.0-only`)**. See [`LICENSE`](LICENSE) and [`COPYING`](COPYING) for full license terms.
