[简体中文](README.md) | English

<p align="center">
  <img src="docs/logo.svg" width="96" height="96" alt="Glow Logo">
</p>

# Glow

Per-observer entity & block outline mod for **Minecraft Bedrock `1.26.60`** (`1.26.60.05` Windows Client / `1.26.60.06` BDS Server) on **LeviLamina `>=26.60.8 <26.61.0`**.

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

- **Per-Observer Visibility Isolation**: Player A sees their own marked entity & block outlines and colors without affecting Player B or uninvolved observers.
- **Real-Shape Block Outlines & Same-Color Merging (`/glow block`)**: Outlines both full cubes and non-full block shapes (`oak_stairs`, `oak_slab`, `chest`, `oak_fence`, etc.), merges adjacent 6-connected same-color blocks into a seamless outer silhouette (`blockMerge` on by default), shares through-wall X-Ray visibility, depth ordering, dark edge, halo, `duration`, and local `/glowstyle` (`F7`/`F8`) toggles with entities, and supports configurable break cleanup (`blockClearOnBreak`, `on` by default; preserves air-coordinate outlines when `off`).
- **Timed Outlines & Final-2s Pulse (`duration`)**: Schedule temporary entity or block highlights (`duration <seconds>`) persisted in SQLite (`schema v5`) with automatic expiry purge and a smooth 2-second client-side pre-expiry fade/pulse animated via per-owner HLSL palette alpha without packet spam.
- **Generalized Entity & Block Auto-Glow Rules (`/glow rule`, `/glow block rule`)**: Match entities automatically by scoreboard **tag**, **entity type** (`minecraft:skeleton`, etc.), maximum block **range**, and low-HP percentage (`hp`), and match nearby blocks by **`block_type` + `range`** (default `16`, max `48` blocks), scoped per viewer or globally (`explicit > viewer > global`, higher specificity DESC, then `ruleKey` ASC).
- **RenderDragon D3D12 `1×` Mask + 8×8 Tile Pipeline**: Offscreen non-MSAA coverage capture renders both entities and block shapes cleanly without world-block/UI pollution, supports up to `254` concurrent palette slots (`32` default `maxTargets`), preserves depth ordering between overlapping entities and blocks, renders cleanly behind opaque walls, and captures `Warden`, `AreaEffectCloud` particle quads, `Lightning`, and `OminousItemSpawner` display items.
- **Client Local Toggle, Hotkeys & Graphical Settings Panel (`/glowstyle`, `F7`/`F8`)**: Toggle all Glow outlines locally (`F7` by default, with HUD actionbar confirmation), customize remappable hotkeys, width (`0.5..2.0`), `haloIntensity` (`0.0..2.0`), and `darkEdge`/`halo` overrides via commands or the native **Glow Client Settings** `CustomForm` panel (`/glowstyle ui` or `F8`) without OP permission, persisted atomically to `mods/Glow/config/client_style.json`.
- **SQLite Persistence & Ordered Delta Sync**: Stores entity/block marks, deadlines, auto-rules, and world settings under `<world>/glow/state.sqlite3` (`schema v5` with automatic v2/v3/v4 migration), syncing cleanly across hot rejoins, chunk unloads, and world reloads.
- **Versioned Native C API (`glowGetApiV1`)**: Exposes a backward-compatible C ABI in [`include/glow/api_v1.h`](include/glow/api_v1.h) with `GLOW_API_V1_HAS_FIELD` extensions (`set_mark_with_ttl`, `get_mark_info`, `request_set_mark_with_ttl`, `set_auto_rule`, `clear_auto_rule`, plus `set_block_mark`, `clear_block_mark`, `get_block_mark_info`, `request_set_block_mark`, `request_clear_block_mark`, `set_block_auto_rule`, `clear_block_auto_rule`) for companion LeviLamina mods.

---

## Commands

### Server / Host Commands (`/glow`, requires `GameDirectors` / OP)

- **Explicit & timed entity marks**:
  - `/glow set <targets> <color> [players <observers>] [duration <seconds>]`
  - `/glow clear <targets> [players <observers>]`
- **Auto-glow rules** (`explicit > viewer > global` > higher specificity DESC > lexicographical `ruleKey` ASC):
  - `/glow rule set <tag_or_expr> <color> [players <observers>]` *(tag name or composite expression like `type=skeleton,range=12,hp<=50`)*
  - `/glow rule type <entity_type> <color> [range <blocks>] [hp <max_hp>] [players <observers>]`
  - `/glow rule tag <tag> <color> [range <blocks>] [hp <max_hp>] [players <observers>]`
  - `/glow rule clear <tag_or_rule_key> [players <observers>]`
  - `/glow rule clear_type <entity_type> [players <observers>]`
  - `/glow rule clear_all [players <observers>]`
  - `/glow rule list`
- **Explicit & timed block marks (`fill`/`clear_area` max `4096` blocks)**:
  - `/glow block set <pos> <color> [players <observers>] [duration <seconds>]`
  - `/glow block clear <pos> [players <observers>]`
  - `/glow block fill <from> <to> <color> [players <observers>] [duration <seconds>]`
  - `/glow block clear_area <from> <to> [players <observers>]`
  - `/glow block clear_all [players <observers>]`
- **Block auto-glow rules** (`default range 16`, `max 48`):
  - `/glow block rule set <block_type> <color> [range <blocks>] [players <observers>]`
  - `/glow block rule clear <block_type> [players <observers>]`
  - `/glow block rule clear_all [players <observers>]`
  - `/glow block rule list`
- **World rendering settings**:
  - `/glow config darkEdge on|off` *(default: `on`)*
  - `/glow config halo on|off` *(default: `off`)*
  - `/glow config maxTargets <count>` *(`1..254`, default: `32`)*
  - `/glow config blockMerge on|off` *(default: `on`)*
  - `/glow config blockClearOnBreak on|off` *(default: `on`)*

Supported `<color>` formats:
- 6-digit hex strings: quoted `"#RRGGBB"`, `0xRRGGBB` / `0XRRGGBB`, or bare `RRGGBB`
- 30 case-insensitive named colors: `aqua`, `black`, `blue`, `brown`, `cyan`, `dark_aqua`, `dark_blue`, `dark_gray`, `dark_green`, `dark_grey`, `dark_purple`, `dark_red`, `gold`, `gray`, `green`, `grey`, `light_purple`, `lime`, `magenta`, `maroon`, `navy`, `olive`, `orange`, `pink`, `purple`, `red`, `silver`, `teal`, `white`, `yellow`

### Client Local Commands, Hotkeys & UI (`/glowstyle`, permission `Any`)

Persists to `mods/Glow/config/client_style.json`:

- `/glowstyle` or `/glowstyle show` — display active local style settings & hotkeys
- `/glowstyle on|off|toggle` — turn all Glow outlines on/off locally *(default: `on`)*
- `/glowstyle ui` — open the graphical **Glow Client Settings** panel (`CustomForm`, works in Singleplayer & Glow-enabled BDS Multiplayer)
- `/glowstyle key <name|none>` — remap the outline toggle hotkey *(default: `F7`)*
- `/glowstyle ui_key <name|none>` — remap the settings panel hotkey *(default: `F8`)*
- `/glowstyle width <0.5..2.0>` — scale outline stroke thickness *(default: `1.0`)*
- `/glowstyle halo_intensity <0.0..2.0>` — adjust outer halo glow multiplier *(default: `1.0`)*
- `/glowstyle dark_edge <auto|on|off>` — follow world setting (`auto`) or force `on`/`off` locally
- `/glowstyle halo <auto|on|off>` — follow world setting (`auto`) or force `on`/`off` locally
- `/glowstyle reload` — reload `client_style.json` from disk
- `/glowstyle reset` — reset local style overrides, enabled toggle, and hotkeys back to defaults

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
    if (candidate && candidate->version == 1 && candidate->size >= GLOW_API_V1_0_MIN_SIZE) {
        api = candidate;
    }
}

GlowContextV1 ctx = {0};
if (api && api->get_context(&ctx) == GLOW_OK && (ctx.capabilities & GLOW_CAP_LOCAL_WRITE)) {
    GlowPlayerKeyV1 viewer = {viewerUuidA, viewerUuidB};
    GlowTargetKeyV1 target = {GLOW_TARGET_ACTOR, 0, (uint64_t)actorUniqueRawId, 0};
    GlowRgbV1       gold   = {255, 170, 0};
    if (GLOW_API_V1_HAS_FIELD(api, set_mark_with_ttl)) {
        api->set_mark_with_ttl(viewer, target, gold, 5000); /* 5s TTL; 0 = permanent */
    } else {
        api->set_mark(viewer, target, gold);
    }
}
```

- On authoritative hosts (`GLOW_ROLE_AUTHORITY`), call entity APIs (`set_mark`, `set_mark_with_ttl`, `clear_mark`, `get_mark`, `get_mark_info`, `set_auto_rule`, `clear_auto_rule`) and block APIs (`set_block_mark`, `clear_block_mark`, `get_block_mark_info`, `set_block_auto_rule`, `clear_block_auto_rule`) synchronously on the game thread.
- On remote clients (`GLOW_ROLE_REMOTE`), inspect `ctx.sync == GLOW_SYNC_READY` and mutate asynchronously with `request_set_mark`, `request_set_mark_with_ttl`, `request_clear_mark`, `request_set_block_mark`, or `request_clear_block_mark` + `poll_result`.

---

## Architecture & Repository Layout

```text
include/glow/api_v1.h            Versioned public C API (glowGetApiV1 / GlowApiV1 entity + block extensions)
src/core/                        Pure C++20 domain logic (colors, nearest-N selection, TTL pulse alpha, block outline grouping, auto-rules, sync codec, client style)
src/host/                        Authoritative SQLite v5 store (entity & block marks/rules), RemovalJournal, commands, CustomForm UI, packet sync
src/mod/                         LeviLamina mod entry, native C API export, memory operators
src-server/                      Server-only runtime module
src-client/                      Client runtime, /glowstyle store & KeyInputEvent listener, block shape extractor, RenderDragon D3D12 hook & 1x outline pipeline
src-client/render/shaders/       7 HLSL files compiled into 14 SM 6.0 DXIL shaders in GlowShaderBytes.inc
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
| **v1.3.0 Dual Builds & Offline Tests (Block Outlines)** | Passed | Rebuilt server & client Release targets (`xmake` + `clang-cl` C++20, `LeviLamina 26.60.8` SDK) into `Glow-26.60-server-win-x64.zip` (`368,837` B) and `Glow-26.60-client-win-x64.zip` (`714,995` B); verified `glowGetApiV1` export, `/PDBALTPATH:Glow.pdb`, zero embedded local drive paths; compiled 14 DXIL shaders from 7 HLSL files zero `-WX` warnings; passed `test_core_storage_sync.cpp` (block outline keys/merges/config/rules/schema v5 migration/C API/sync codec) and `test_d3d12_mask.cpp` on **WARP** and **NVIDIA GeForce RTX 4060 Laptop GPU** (5 block shape/merge/X-Ray/depth GPU tests + `2560×1440` median GPU timestamps: `1 target (darkEdge)` `0.053248 ms`, `32 targets (line)` `0.072704 ms`, `32 targets (darkEdge)` `0.07168 ms`, `32 targets (halo)` `0.083968 ms`, `32 targets (darkEdge + halo)` `0.083968 ms`). |
| **LeviLamina `26.60.14` Live Verification (`v1.3.0` Block Outlines)** | Passed (BDS `1.26.60.06` <-> Client `1.26.60.05`) | Verified pre-cleanup Release ZIP (`368,836` B / `714,994` B; identical runtime code) across real non-full shapes (`oak_stairs`, `oak_slab`, `chest`, `oak_fence`: `diff=4873, gold=660, cyan=400, mag=539, mint=325`), 6-connected same-color merging (`blockMerge` `off` vs `on`: `diff=611, gold=276`), entity+block mixed depth ordering & through-wall X-Ray (`cyan=482, magenta=531`), `block_type` + `range` auto-rules (`diff=3104, cyan=466`), `blockClearOnBreak` (`on`: `gold=0` vs `off`: `gold=468`), timed block expiry (`mag=464` -> `mag=0`), `/glowstyle off`/`on` (`mag=0` -> `mag=464`), and clean BDS `stop` (`ExitCode 0`). |
| **v1.2.0 Dual Builds & Offline Tests** | Passed | Compiled server & client Release targets (`xmake` + `clang-cl` C++20, `LeviLamina 26.60.8` SDK) into `Glow-26.60-server-win-x64.zip` (`278,072` B CI / `287,876` B local) and `Glow-26.60-client-win-x64.zip` (`579,105` B CI / `593,373` B local); verified `glowGetApiV1` export, `/PDBALTPATH:Glow.pdb`, zero embedded local drive paths; compiled 13 DXIL shaders zero `-WX` warnings; passed `test_core_storage_sync.cpp` (TTL, SQLite v2/v3->v4 migration, generalized `auto_rules`, v1.2 `GlowApiV1`, `ClientStyleConfig` hotkeys/enabled JSON, journal recovery, sync codec) and `test_d3d12_mask.cpp` on **WARP** and **Hardware GPU** (including per-owner palette alpha attenuation, `widthScale` `0.5`/`2.0` wide, & `haloIntensity` `0.0`/`1.0`/`2.0`). |
| **LeviLamina `26.60.14` Live Verification (`v1.2.0`)** | Passed (`v1.2.0`, BDS `1.26.60.06` <-> Client `1.26.60.05`) | Verified dual-side loading, timed outline (`duration 7`: active `diff=3043, magenta=1108`, final-2s pulse window, auto-expiry `magenta=0`), generalized rules (`type=minecraft:skeleton,range=12` `mint=1020` at 5m & `mint=0` at 18m; `type=minecraft:skeleton,hp<=50` `red=0` full HP & `red=1058` damaged), `/glowstyle off` (`magenta=0`), `/glowstyle key G` + physical keypress (`magenta=1141`), `/glowstyle ui` & `F8` hotkey opening native `Glow Client Settings` `CustomForm` (`Outline Width Scale (percent) : 100`, `Halo Intensity (percent) : 100`), and clean BDS `stop` (`ExitCode 0`). |
| **v1.1.0 Dual Builds & Offline Tests** | Passed | Compiled server & client Release targets (`xmake` + `clang-cl` C++20, `LeviLamina 26.60.8` SDK) into `Glow-26.60-server-win-x64.zip` (`156,611` B CI) and `Glow-26.60-client-win-x64.zip` (`487,909` B CI); verified `glowGetApiV1` export, `/PDBALTPATH:Glow.pdb`, zero embedded local drive paths; compiled 13 DXIL shaders zero `-WX` warnings; passed `test_core_storage_sync.cpp` (colors, SQLite v2->v3 migration, `tag_rules`, `ClientStyleConfig` JSON, journal recovery, sync codec) and `test_d3d12_mask.cpp` on **WARP** and **Hardware GPU** (including `widthScale` `0.5`/`2.0` wide & `haloIntensity` `0.0`/`1.0`/`2.0`). |
| **LeviLamina `26.60.14` Live Verification (`v1.1.0`)** | Passed (`v1.1.0`, BDS `1.26.60.06` <-> Client `1.26.60.05`) | Verified dual-side loading (`Glow: individual actor render hooks 0 0 held item 0`, `Glow registered client command /glowstyle`, `Glow received initial observer snapshot`), `/glow rule set glow_boss ff33cc` + tag auto-outline (`diff=2929`, `magenta=1085`), `/glowstyle width 2.0`, `halo on`, `halo_intensity 1.8`, `dark_edge on` (`diff=20805`, `magenta=2049`) with atomic persistence to `client_style.json`, `/glowstyle reset` + `reload`, rule clear (`magenta=0`), and clean BDS `stop` (`ExitCode 0`). |
| **Dedicated Server, Hot Rejoin & Public C API** | Passed (`v1.0.0`, BDS `1.26.60.06` <-> Client `1.26.60.05`) | Verified initial observer snapshot sync (`Glow observer synchronization started` / `Glow received initial observer snapshot`), hot-rejoin recovery after disconnect (`Client snapshot log count=2`), clean BDS `stop` (`ExitCode 0`), and `tests/api_probe/` (`GLOW_ROLE_AUTHORITY` synchronous read/write `LOCAL_PASS`; `GLOW_ROLE_REMOTE` observer isolation `wrongViewerDenied: true`, `REMOTE_OP_PASS`, and `GLOW_DENIED (7)` after `deop` `REMOTE_DEOP_PASS`). |
| **Live Rendering & Special Entities** | Passed (`v1.0.0`, `1280×720`) | Verified singleplayer (`01`–`18`: multi-color, occlusion, selective clear, 4 style permutations, bit-exact through-wall preservation `maxDelta=0`, armor/handheld dedup, slime/invisibility, first-person exclusion, third-person cape, 32-target cap, SQLite reload, `GlowPoseCheck`), multiplayer hex colors & long-distance chunk reload (`mp_01`–`mp_08`), and `Warden`, `AreaEffectCloud`, `Lightning`, and `OminousItemSpawner` (`sp_01`–`sp_13`; showcase stills in `docs/showcase/`). |
| **Performance (`2560×1440` Fancy & GPU Timestamps)** | Measured (`v1.0.0` Live + `v1.1.0`/`v1.2.0` Offline GPU) | **Live `2560×1440` Fancy (`v1.0.0`, 32 skeletons, 8× scene MSAA / `1×` outline mask, `PresentMon` `15s` runs)**: `off` (`n=4`) **`311.67 FPS`** (`3.213 ms`, P95 `4.265 ms`, `GPUBusy 1.827 ms`); `line` (`n=2`) **`250.95 FPS`** (`+0.830 ms`); `darkEdge` (`n=2`) **`243.57 FPS`** (`+0.923 ms`); `halo` (`n=2`) **`230.79 FPS`** (`+1.218 ms`); `darkEdge + halo` (`n=2`) **`245.22 FPS`** (`+0.869 ms`).<br>**Offline `2560×1440` GPU Timestamps (`v1.1.0`, RTX 4060 Laptop GPU, `test_d3d12_mask.cpp`)**: `1 target (darkEdge)` **`0.059 ms`**, `32 targets (line)` **`0.082 ms`**, `32 targets (darkEdge)` **`0.083 ms`**, `32 targets (halo)` **`0.097 ms`**, `32 targets (darkEdge + halo)` **`0.097 ms`**.<br>**Offline `2560×1440` GPU Timestamps (`v1.2.0`, NVIDIA GeForce RTX 4060 Laptop GPU, `test_d3d12_mask.cpp`)**: `1 target (darkEdge)` median **`0.05632 ms`** (`0.056 ms`), `32 targets (line)` **`0.077824 ms`** (`0.078 ms`), `32 targets (darkEdge)` **`0.073728 ms`** (`0.074 ms`), `32 targets (halo)` **`0.084992 ms`** (`0.085 ms`), `32 targets (darkEdge + halo)` **`0.084992 ms`** (`0.085 ms`). |

---

## License

Licensed under the **GNU Lesser General Public License v3.0 (`LGPL-3.0-only`)**. See [`LICENSE`](LICENSE) and [`COPYING`](COPYING) for full license terms.
