# Glow 26.60

Per-observer entity outline mod for Minecraft Bedrock (`1.26.60.05` Windows Client / `1.26.60.06` BDS Server) targeting **LeviLamina `26.60.8`**.

## Installation

- **BDS Server (`lip`)**:
  ```powershell
  lip install github.com/wltbal7/Glow
  ```
- **Windows Client (`LeviLauncher`)**: Install `github.com/wltbal7/Glow` directly from LeviLauncher (requires LeviLamina `>=26.60.8 <26.61.0`).
- **Manual Release ZIP**: Download the matching archive from Releases (`Glow-26.60-client-win-x64.zip` for client, `Glow-26.60-server-win-x64.zip` for server) and extract its `Glow/` folder into `mods/`.

## Pinned Baseline

- **LeviLamina SDK**: `26.60.8` (official template baseline commit `b7545256a554a3a223c1c860dbc1f98c9f898913`)
- **Minecraft Bedrock Client**: Windows `1.26.60.05`
- **Minecraft Bedrock Dedicated Server**: Windows `1.26.60.06`
- **Language / Toolchain**: C++20 via `clang-cl`, `xmake`, DirectX Shader Compiler (`dxc.exe`, SM 6.0)
- **Mod Name / Command Root / Save Dir**: `Glow` / `/glow` / `<world>/glow/state.sqlite3`

## Architecture & Repository Layout

```text
include/glow/api_v1.h            Public versioned C API (glowGetApiV1 / GlowApiV1)
src/core/                        Pure C++ domain logic (color parser, nearest-N selection, ordered sync codec)
src/host/                        Authoritative SQLite store, crash-safe RemovalJournal/ColdRemovalJournal, commands, packet sync
src/mod/                         Mod lifecycle entry (Glow), native C API export, LeviLamina memory operators
src-server/                      Server-only runtime module
src-client/                      Client runtime + RenderDragon D3D12 hook, command-list capture & 1x 3-pass outline pipeline
src-client/render/shaders/       6 HLSL shaders -> compiled to 9 DXIL permutations in GlowShaderBytes.inc
tools/compile_shaders.ps1        Reproducible DXC SM 6.0 shader compiler script
tools/package.ps1                Deterministic client/server ZIP packager
tests/                           Standalone unit tests (core/SQLite/sync), D3D12 GPU benchmark, & live api_probe mod
```

## Commands

Requires GameDirectors / OP permission:

- `/glow set <targets> <color> players <observers>`
- `/glow clear <targets> players <observers>`
- `/glow config darkEdge on|off` (default: `on`)
- `/glow config halo on|off` (default: `off`)
- `/glow config maxTargets <count>` (`1..254`, default: `32`)

Supported `<color>` inputs:
- 6-digit hex strings: quoted `"#RRGGBB"`, `0xRRGGBB` / `0XRRGGBB`, or bare `RRGGBB`
- Case-insensitive named colors: `aqua`, `black`, `blue`, `brown`, `cyan`, `dark_aqua`, `dark_blue`, `dark_gray`, `dark_green`, `dark_grey`, `dark_purple`, `dark_red`, `gold`, `gray`, `green`, `grey`, `light_purple`, `lime`, `magenta`, `maroon`, `navy`, `olive`, `orange`, `pink`, `purple`, `red`, `silver`, `teal`, `white`, `yellow`

## Public C API (`glow/api_v1.h`)

`Glow.dll` exports `GlowApiV1 const* glowGetApiV1(void)`:

- **Local authority (`GLOW_ROLE_AUTHORITY`)**: synchronous `set_mark`, `clear_mark`, `get_mark`, `get_context`
- **Synced remote client (`GLOW_ROLE_REMOTE`)**: replica reads via `get_mark` and async mutations via `request_set_mark` / `request_clear_mark` + `poll_result`
- Always inspect `api->version` (`1`) and `api->size` before reading struct fields.

## Reproducible Build, Packaging & Tests

### 1. Compile Shaders

Requires Windows SDK 10.0.22621.0 `dxc.exe`:

```powershell
powershell -ExecutionPolicy Bypass -File tools\compile_shaders.ps1
```

### 2. Build & Package (Server / Client)

```powershell
# Server target
xmake f -y -p windows -a x64 -m release --toolchain=clang-cl --target_type=server
xmake -y
powershell -ExecutionPolicy Bypass -File tools\package.ps1 -Platform server -BuildRoot . -OutputPath dist\Glow-26.60-server-win-x64.zip

# Client target
xmake f -y -p windows -a x64 -m release --toolchain=clang-cl --target_type=client
xmake -y
powershell -ExecutionPolicy Bypass -File tools\package.ps1 -Platform client -BuildRoot . -OutputPath dist\Glow-26.60-client-win-x64.zip
```

### 3. Standalone Verification Harnesses

Compile and run with `vcvars64.bat` + `clang-cl`:

- **Core, SQLite storage, journal recovery & sync codec**: `tests/test_core_storage_sync.cpp` (`/link winsqlite3.lib`)
- **D3D12 1× non-MSAA outline pipeline correctness (WARP + Hardware GPU) & 2560×1440 GPU timestamps**: `tests/test_d3d12_mask.cpp` (`/link d3d12.lib dxgi.lib`)

## Verification Ledger (完成口径)

| 维度 | 状态 | 实测证据与说明 |
| --- | --- | --- |
| **源码可构建与离线单测** | 已验证 | 在隔离构建环境使用 `clang-cl` (`C++20`, `LeviLamina 26.60.8`) 基于同一份源码完成 `--target_type=server` 与 `--target_type=client` Release 构建并打包为 `dist/Glow-26.60-server-win-x64.zip`（`140,539` bytes）与 `dist/Glow-26.60-client-win-x64.zip`（`369,699` bytes），校验和记录于 `dist/SHA256SUMS.txt`；两个 `Glow.dll` 均通过 `dumpbin /exports` 验证导出 `glowGetApiV1`（且已通过 `/PDBALTPATH:Glow.pdb` 抹除构建目录盘符路径）；9 个 DXIL 着色器零警告编译；`tests/test_core_storage_sync.cpp` 全部通过（含 `"#RRGGBB"` / `0xRRGGBB` / `RRGGBB`、SQLite、Journal 与有序同步状态机）。 |
| **对应端与公共 C API** | 已验证（加载、联机、热重连与 `glowGetApiV1`） | **BDS `1.26.60.06` ↔ Client `1.26.60.05`（`Glow v1.0.0` + `GlowApiProbe v1.0.0`）**：实测初始入服（`Glow observer synchronization started` / `Glow received initial observer snapshot`）、同进程退服热重连恢复（`Client snapshot log count=2`，已修复 `WorldSync::tickServer` 在 LeviLamina `ClientPacketPeers` 主动离服保留状态下的重连丢包）及 BDS 正常 `stop` 退出（`ExitCode 0`）。<br>**公共 C API 实测（`tests/api_probe/`）**：服务端 `GLOW_ROLE_AUTHORITY` 同步读取/写入通过（`LOCAL_PASS`）；客户端 `GLOW_ROLE_REMOTE` 在 OP 状态下验证跨观察者隔离（`wrongViewerDenied: true`）、远程改色/清除通过（`REMOTE_OP_PASS`），在 `deop` 后稳定返回 `GLOW_DENIED (7)`（`REMOTE_DEOP_PASS`）。 |
| **游戏内视觉与特殊实体** | 已验证（单机、联机与 4 类特殊实体） | - **单机基础与材质包（`1280×720`，`01`–`18`）**：多色/镂空/选择性清除、`darkEdge`/`halo` 4 模式、隔墙透视且墙面逐比特无损（`maxDelta=0`）、盔甲与手持物品去重、隐身/史莱姆半透明外壳、第一人称自剔除与第三人称披风、32 目标上限截断、SQLite 持久化恢复，以及 `GlowPoseCheck` 自定义骨骼几何贴合（详见 `tests/runtime-artifacts/report.md`）。<br>- **BDS 联机与十六进制颜色（`mp_01`–`mp_08`）**：实测观察者隔离、无引号 `ff33cc`、前缀 `0x00ff88` + `halo on`、隔墙高亮、热重连恢复与远距区块卸载重载（`(500, 100, 500)` 往返）。<br>- **特殊渲染实体（`sp_01`–`sp_13`）**：实机验证 `Warden`（含双角开放与隔墙）、`AreaEffectCloud`（原生粒子片捕捉 `matched particle upload to the original mesh positions` 开放与隔墙）、`Lightning` 及 `OminousItemSpawner`（`attributed ominous display actor ... to spawner ...` 精确描边与清除）。<br>（单机可复现边界：同机 BeDD 双客户端同时入服探测中，第 2 个本地客户端因 `BeDD` 未能挂钩 `ClientInstance::update` 且共享本地 XUID 会话而未连入，跨观察者隔离改由 `GlowApiProbe` 服务端跨观察者标记实测覆盖。） |
| **性能已实测（离线 + 实机）** | 已实测（`2560×1440` Fancy + 离线 GPU） | **实机 `2560×1440` Fancy（Client `1.26.60.05`，32 骷髅，8× 场景 MSAA / `1×` 轮廓遮罩，`PresentMon-2.3.1-x64.exe` 两轮对称 15s 采样，`tests/runtime-artifacts/perf-1440p-live.json`）**：<br>- `off`（基线，`n=4`）：mean **`311.67 FPS`**（`3.213 ms`, P95 `4.265 ms`, `GPUBusy 1.827 ms`）<br>- `line`（`n=2`）：mean **`250.95 FPS`**（`4.042 ms`, `+0.830 ms`, P95 `5.537 ms`, `GPUBusy 2.969 ms`）<br>- `darkEdge`（默认，`n=2`）：mean **`243.57 FPS`**（`4.136 ms`, `+0.923 ms`, P95 `5.707 ms`, `GPUBusy 3.013 ms`）<br>- `halo`（`n=2`）：mean **`230.79 FPS`**（`4.431 ms`, `+1.218 ms`, P95 `5.953 ms`, `GPUBusy 3.068 ms`）<br>- `darkEdge + halo`（`n=2`）：mean **`245.22 FPS`**（`4.082 ms`, `+0.869 ms`, P95 `5.517 ms`, `GPUBusy 3.063 ms`）<br>**离线 `2560×1440` GPU Timestamp 实测（NVIDIA RTX 4060 Laptop GPU，`tests/test_d3d12_mask.cpp`）**：`1 target (darkEdge)` **`0.058 ms`**，`32 targets (line)` **`0.081 ms`**，`32 targets (darkEdge)` **`0.097 ms`**，`32 targets (halo)` **`0.114 ms`**，`32 targets (darkEdge + halo)` **`0.114 ms`**。 |
