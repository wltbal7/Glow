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
| **对应端已载入** | 已验证（加载、指令与持久化） | **BDS `1.26.60.06`**：加载 `Glow v1.0.0`（`Glow 1.0.0 server runtime active on BDS`），实测 `/glow config darkEdge off`、`/glow config halo on`、`/glow config maxTargets 16`、`/glow set @e yellow`（返回用法提示）及 `/glow set @e[type=minecraft:skeleton] yellow players @a`，安全退出（`ExitCode 0`）；检查 `worlds/GlowVerifyWorld/glow/state.sqlite3` 验证 `PRAGMA user_version = 2` 且 `settings=(0, 1, 16)`，二次重启并 `stop` 后数据完整保留。<br>**Windows Client `1.26.60.05`**：在 `LeviLamina 26.60.8` 与无头 `BeDD v0.4.0`（PID `36708`，`Glow-26.60-client-win-x64.zip`）下加载 `Glow v1.0.0`，`ActorRenderDispatcher` / `ItemInHandRenderer`、`DDRv2`、`FrameBuilder slot 111` 与 `invisible actor capture` 钩子均返回 `0`，成功安装 `38` 个 D3D12 钩子，日志输出 `Glow enabled` 并正常关闭，无 Glow 报错。 |
| **游戏内视觉已验证** | **部分已验证**（单机实机已测，余项待测） | **已实测通过（Windows Client `1.26.60.05` `1280×720` 单机世界，详见 `tests/runtime-artifacts/report.md` 截图 `01`–`15`）**：<br>- 开放空间双色（`cyan`/`yellow`）与骨骼肋骨镂空、按实体选择性 `/glow clear`（`01`–`03`）<br>- 引号 `#RRGGBB`（`"#ff33cc"`）与全部 4 种描边组合（纯描边 / `darkEdge` / `halo` / `darkEdge + halo`，`04`–`07`）<br>- 隔墙透视与墙面像素逐比特无损保留（`08` vs `09`：左右骷髅躯干内 `156/156` 像素及空白墙面 `24321/24321` 像素均 `maxDelta=0`）<br>- 前后实体交错深度遮挡、钻石头盔/铁胸甲/手持钻石剑及重复手持模型去重（`10`，日志 `skipped duplicate held-item model`）<br>- 隐身骷髅保留完整 `orange` 轮廓（`11`）与史莱姆半透明外壳 `aqua` 描边（`11`）<br>- 第一人称自剔除与第三人称含披风显示 `gold`（`12`–`13`）<br>- 重进存档后 SQLite 持久化标记自动恢复（`15`）<br>（另：离线 `tests/test_d3d12_mask.cpp` 在 WARP 与 RTX 4060 上通过正反向深度与各种轮廓/镂空测试。）<br>**未在实机内测试**：`Warden` / `Lightning` / `OminousItemSpawner` / `AreaEffectCloud` 实景表现，以及双客户端连接 BDS/LAN 的多人联机同步实景视觉。 |
| **资源包兼容已验证** | **已验证**（自定义骷髅几何体） | 在 Windows Client `1.26.60.05` 加载自定义骨骼几何资源包 `GlowPoseCheck`（覆盖 `geometry.skeleton.v1.8` 与 `geometry.skeleton`，在 `head` 上追加宽横梁 `[-14, 34, -2]`、`[28, 5, 4]`），实测无遮挡与隔墙透视描边均贴合自定义几何体轮廓（截图 `16`–`18`）；隔墙对比图 `17` vs `18` 验证 `8,505` 个描边差异像素，同时空白墙面与躯干内部共 `91,057/91,057` 检查像素满足 `maxDelta=0`。 |
| **性能已实测** | **部分实测**（已测实机 32 目标上限与离线 2560×1440 GPU，未测实机 120 FPS 总帧率） | **实机客户端 `1.26.60.05`**：在 36 个实体的场景下验证按距离截断为 `32 selected targets` / `composited 32 entity outlines`（截图 `14`）。<br>**未测**：游戏内 2560×1440 Fancy 约 120 FPS + 32 骷髅场景的总帧率计数器实测。<br>**离线 2560×1440 GPU Timestamp 实测（NVIDIA GeForce RTX 4060 Laptop GPU，`tests/test_d3d12_mask.cpp`）**：<br>- `1 target (darkEdge)`：median **`0.057 ms`**（mean `0.058 ms`, P95 `0.058 ms`）<br>- `32 targets (line only)`：median **`0.079 ms`**（mean `0.079 ms`, P95 `0.080 ms`）<br>- `32 targets (darkEdge [default])`：median **`0.094 ms`**（mean `0.094 ms`, P95 `0.095 ms`），低于 `0.141 ms`（120 → 118 FPS）预算<br>- `32 targets (halo only)`：median **`0.112 ms`**（mean `0.111 ms`, P95 `0.113 ms`）<br>- `32 targets (darkEdge + halo)`：median **`0.112 ms`**（mean `0.111 ms`, P95 `0.113 ms`） |
