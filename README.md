# Glow 26.60

Per-observer entity outline mod for Minecraft Bedrock (`1.26.60.05` Windows Client / `1.26.60.06` BDS Server) targeting **LeviLamina `26.60.8`**.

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
tests/                           Standalone unit tests (core/SQLite/sync) & D3D12 correctness + GPU timestamp benchmark
```

## Commands

Requires GameDirectors / OP permission:

- `/glow set <targets> <color> players <observers>`
- `/glow clear <targets> players <observers>`
- `/glow config darkEdge on|off` (default: `on`)
- `/glow config halo on|off` (default: `off`)
- `/glow config maxTargets <count>` (`1..254`, default: `32`)

Supported `<color>` inputs:
- `#RRGGBB` hex strings (quoted or unquoted)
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
| **源码可构建** | 已验证 | 在隔离构建根目录使用 `clang-cl` (`C++20`, `LeviLamina 26.60.8`) 基于同一份源码完成 `--target_type=server` 与 `--target_type=client` Release 构建并打包为 `dist/Glow-26.60-server-win-x64.zip` 与 `dist/Glow-26.60-client-win-x64.zip`；两个 `Glow.dll` 均验证导出 `glowGetApiV1`；9 个 DXIL 着色器通过 `dxc.exe -O3 -WX` 零警告编译；`tests/test_core_storage_sync.cpp` 全部通过（`[PASS] All core, storage, and sync tests passed.`）。 |
| **对应端已载入** | 已验证（加载、指令与持久化） | **BDS `1.26.60.06`**：加载 `Glow v1.0.0`（`Glow 1.0.0 server runtime active on BDS`），实测 `/glow config darkEdge off`、`/glow config halo on`、`/glow config maxTargets 16`、`/glow set @e yellow`（返回用法提示）及 `/glow set @e[type=minecraft:skeleton] yellow players @a`，安全退出（`ExitCode 0`）；检查 `worlds/GlowVerifyWorld/glow/state.sqlite3` 验证 `PRAGMA user_version = 2` 且 `settings=(0, 1, 16)`，二次重启并 `stop` 后数据完整保留。<br>**Windows Client `1.26.60.05`**：在 `LeviLamina 26.60.8` 下启动加载 `Glow v1.0.0`，`DataDrivenRendererV2` / `ActorRenderDispatcher` / `ItemInHandRenderer` 钩子全部返回 `0`，日志输出 `Glow enabled`，正常关闭。 |
| **游戏内视觉已验证** | **未验证**（仅离线 D3D12 验证） | 未在交互式游戏世界内运行实景视觉检查（可见/遮挡/穿透保留墙面纹理、第一人称自剔除与第三人称显示、骷髅/盔甲/手持物/透明实体/Slime/Warden/Lightning/OminousItemSpawner/AreaEffectCloud 及多人联机同步等需游戏内实测）。离线 D3D12 独立测试 `tests/test_d3d12_mask.cpp` 在 **WARP** 与 **RTX 4060** 上全部通过：墙面像素逐比特一致、骨骼镂空、4 种样式组合、正向与反向深度（前后遮挡翻转与镂空透视）、按距离缩放线宽与全不透明内部 tile 跳过均验证通过。 |
| **资源包兼容已验证** | **未验证** | 未在游戏内加载自定义骨骼动作/模型资源包实测。仅验证客户端启动时已成功挂钩 `DataDrivenRendererV2` 与 `ActorRenderDispatcher`。 |
| **性能已实测** | **未验证**游戏内帧率（仅离线 2560×1440 GPU 实测） | 未在游戏内 2560×1440 Fancy ~120 FPS + 32 骷髅实体场景中实测总 FPS。<br>在 **NVIDIA GeForce RTX 4060 Laptop GPU** 上执行 `tests/test_d3d12_mask.cpp` `2560×1440` GPU Timestamp 实测（每次基准循环统计中位/均值/P95）：<br>- `1 target (darkEdge)`：median **`0.057 ms`**（mean `0.058 ms`, P95 `0.058 ms`）<br>- `32 targets (line only)`：median **`0.079 ms`**（mean `0.079 ms`, P95 `0.080 ms`）<br>- `32 targets (darkEdge [default])`：median **`0.094 ms`**（mean `0.094 ms`, P95 `0.095 ms`），低于 `0.141 ms`（120 → 118 FPS）预算<br>- `32 targets (halo only)`：median **`0.112 ms`**（mean `0.111 ms`, P95 `0.113 ms`）<br>- `32 targets (darkEdge + halo)`：median **`0.112 ms`**（mean `0.111 ms`, P95 `0.113 ms`） |
