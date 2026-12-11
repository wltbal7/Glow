简体中文 | [English](README.en.md)

<p align="center">
  <img src="docs/logo.svg" width="96" height="96" alt="Glow Logo">
</p>

# Glow

面向 **Minecraft 基岩版 `1.26.60`**（Windows 客户端 `1.26.60.05` / BDS 服务端 `1.26.60.06`）的每观察者独立实体与方块轮廓（发光高亮）模组，基于 **LeviLamina `>=26.60.8 <26.61.0`** 构建。

---

## 效果展示

| 每玩家独立双色轮廓（暗边） | 暗边 + 外发光光晕 | 穿墙透视轮廓 |
| :---: | :---: | :---: |
| ![每玩家独立双色轮廓](docs/showcase/outline-overview.png) | ![暗边与外发光光晕](docs/showcase/outline-halo.png) | ![穿墙透视轮廓](docs/showcase/outline-through-wall.png) |

| 32 目标同屏高性能渲染 | 复杂动画模型（监守者） | 滞留药水云原生粒子轮廓 |
| :---: | :---: | :---: |
| ![32 目标同屏渲染](docs/showcase/outline-32-targets.png) | ![监守者双角轮廓](docs/showcase/outline-warden.png) | ![原生粒子轮廓](docs/showcase/outline-particles.png) |

---

## 安装方式

- **BDS 服务端（`lip`）**：
  ```powershell
  lip install github.com/wltbal7/Glow
  ```
- **Windows 客户端（`LeviLauncher`）**：在 LeviLauncher 中直接搜索安装 `github.com/wltbal7/Glow`（依赖 LeviLamina `>=26.60.8 <26.61.0`）。
- **手动安装 ZIP**：前往 [GitHub Releases](https://github.com/wltbal7/Glow/releases) 下载对应平台压缩包（服务端 `Glow-26.60-server-win-x64.zip`、客户端 `Glow-26.60-client-win-x64.zip`），将其中的 `Glow/` 目录解压到 `mods/` 下即可。

---

## 核心特性

- **每玩家独立视觉隔离**：玩家 A 所见的实体与方块高亮及颜色完全独立，不影响玩家 B 或其他观察者视角。
- **真实非完整方块轮廓与同色外轮廓合并（`/glow block`）**：贴合完整方块及非完整方块真实形状（如 `oak_stairs` 楼梯、`oak_slab` 半砖、`chest` 箱子、`oak_fence` 栅栏等）；6 邻接同色方块默认自动合并外轮廓并消除内部接缝（`blockMerge` 默认开启）；默认具备穿墙透视、与实体统一的前后深度排序、暗边、光晕、`duration` 定时过期及 `/glowstyle` / `F7` / `F8` 本地控制；破坏清除策略可通过 `blockClearOnBreak` 配置（默认 `on`，设为 `off` 时保留空气坐标方块框）。
- **定时轮廓与到期前 2 秒呼吸渐变脉冲（`duration`）**：支持为实体与方块高亮指定持续秒数并持久化至 SQLite（Schema v5），服务端自动调度到期清理；到期前 2 秒由客户端着色器通过每观察者调色板 Alpha（HLSL bits `25..31`）零额外网络包平滑衰减闪烁。
- **实体与方块泛化自动发光规则（`/glow rule`、`/glow block rule`）**：实体规则支持按 Tag、**实体类型**、**最大距离**及**血量百分比上限**匹配；方块规则支持按 **`block_type` + `range`**（默认 `16` 格，最大 `48` 格）自动高亮周围方块，支持按指定玩家或全局生效（显式标记 > 玩家规则 > 全局规则 > 规则具体度降序 > `ruleKey` 字典序）。
- **RenderDragon D3D12 `1×` 离屏遮罩 + `8×8` 分块合成管线**：独立离屏渲染同时承载实体与方块真实轮廓且不污染世界场景与 UI；调色板支持多达 `254` 个并发槽位（实体上限默认 `32`）；精确裁决交叠实体/方块的前后归属与隔墙透视，完整适配 `Warden`、`AreaEffectCloud` 原生粒子网格、`Lightning` 与 `OminousItemSpawner` 展示掉落物。
- **客户端开关、快捷键与图形化设置面板（`/glowstyle`、`F7`/`F8`）**：无需 OP 权限，支持本地一键开关所有实体与方块轮廓（默认 `F7` 并显示 HUD Actionbar 反馈）、自定义快捷键、轮廓宽度倍率（`0.5..2.0`）、光晕强度（`0.0..2.0`）及暗边/光晕覆盖，也可通过 `/glowstyle ui` 或 `F8` 打开原生 **Glow Client Settings**（`CustomForm`）图形面板，所有设置原子保存至 `mods/Glow/config/client_style.json`。
- **热重连与区块重载稳态同步**：SQLite 事务存储（Schema v5，支持从 v2/v3/v4 自动无损迁移）与有序增量包协议确保客户端重连、跨距离区块卸载/重载后实体与方块轮廓及定时剩余时间一致恢复。
- **向后兼容的公共 C API（`glowGetApiV1`）**：在保持 `GLOW_API_V1_0_MIN_SIZE`（`64` B）前缀兼容的同时提供 `GLOW_API_V1_HAS_FIELD` 扩展（实体接口与 `set_block_mark`、`clear_block_mark`、`get_block_mark_info`、`request_set_block_mark`、`request_clear_block_mark`、`set_block_auto_rule`、`clear_block_auto_rule`），详见 [`include/glow/api_v1.h`](include/glow/api_v1.h)。

---

## 命令说明

### 服务端 / 房主命令（`/glow`，需要 `GameDirectors` / OP 权限）

- **指定实体高亮与定时清除**：
  - `/glow set <targets> <color> [players <observers>] [duration <seconds>]`
  - `/glow clear <targets> [players <observers>]`
- **自动发光规则**（优先级：显式标记 > 玩家专属规则 > 全局规则 > 规则具体度降序 > `ruleKey` 字典序）：
  - `/glow rule set <tag_or_expr> <color> [players <observers>]` *（支持 Tag 名或组合表达式如 `type=skeleton,range=12,hp<=50`）*
  - `/glow rule type <entity_type> <color> [range <blocks>] [hp <max_hp>] [players <observers>]`
  - `/glow rule tag <tag> <color> [range <blocks>] [hp <max_hp>] [players <observers>]`
  - `/glow rule clear <tag_or_rule_key> [players <observers>]`
  - `/glow rule clear_type <entity_type> [players <observers>]`
  - `/glow rule clear_all [players <observers>]`
  - `/glow rule list`
- **指定坐标与区域方块高亮（`fill`/`clear_area` 单次上限 `4096` 格）**：
  - `/glow block set <pos> <color> [players <observers>] [duration <seconds>]`
  - `/glow block clear <pos> [players <observers>]`
  - `/glow block fill <from> <to> <color> [players <observers>] [duration <seconds>]`
  - `/glow block clear_area <from> <to> [players <observers>]`
  - `/glow block clear_all [players <observers>]`
- **方块自动发光规则**（默认扫描半径 `16` 格，最大 `48` 格）：
  - `/glow block rule set <block_type> <color> [range <blocks>] [players <observers>]`
  - `/glow block rule clear <block_type> [players <observers>]`
  - `/glow block rule clear_all [players <observers>]`
  - `/glow block rule list`
- **全局渲染配置**：
  - `/glow config darkEdge on|off` *（默认：`on`）*
  - `/glow config halo on|off` *（默认：`off`）*
  - `/glow config maxTargets <count>` *（`1..254`，默认：`32`）*
  - `/glow config blockMerge on|off` *（默认：`on`）*
  - `/glow config blockClearOnBreak on|off` *（默认：`on`）*

支持的 `<color>` 格式：
- 6 位十六进制 RGB：带引号 `"#RRGGBB"`、`0xRRGGBB` / `0XRRGGBB` 或裸写 `RRGGBB`
- 30 种大小写不敏感颜色名称：`aqua`, `black`, `blue`, `brown`, `cyan`, `dark_aqua`, `dark_blue`, `dark_gray`, `dark_green`, `dark_grey`, `dark_purple`, `dark_red`, `gold`, `gray`, `green`, `grey`, `light_purple`, `lime`, `magenta`, `maroon`, `navy`, `olive`, `orange`, `pink`, `purple`, `red`, `silver`, `teal`, `white`, `yellow`

### 客户端本地命令、快捷键与图形面板（`/glowstyle`，权限 `Any`）

配置保存于 `mods/Glow/config/client_style.json`：

- `/glowstyle` 或 `/glowstyle show` —— 查看当前本地样式与快捷键配置
- `/glowstyle on|off|toggle` —— 本地快速开启、关闭或切换所有轮廓显示 *（默认：`on`）*
- `/glowstyle ui` —— 打开 **Glow Client Settings** 原生图形设置面板（单机与 BDS 联机均可用）
- `/glowstyle key <name|none>` —— 修改轮廓开关快捷键 *（默认：`F7`）*
- `/glowstyle ui_key <name|none>` —— 修改设置面板快捷键 *（默认：`F8`）*
- `/glowstyle width <0.5..2.0>` —— 调整描边宽度倍率 *（默认：`1.0`）*
- `/glowstyle halo_intensity <0.0..2.0>` —— 调整外发光强度倍率 *（默认：`1.0`）*
- `/glowstyle dark_edge <auto|on|off>` —— 跟随世界配置（`auto`）或本地强制开关暗边
- `/glowstyle halo <auto|on|off>` —— 跟随世界配置（`auto`）或本地强制开关光晕
- `/glowstyle reload` —— 从磁盘重新加载 `client_style.json`
- `/glowstyle reset` —— 重置本地样式、开关与快捷键为默认值

---

## 公共 C API 快速接入（`glow/api_v1.h`）

`Glow.dll` 导出函数 `GlowApiV1 const* glowGetApiV1(void)`，完整接口说明请见 [`docs/c-api.md`](docs/c-api.md)。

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
        api->set_mark_with_ttl(viewer, target, gold, 5000); /* 持续 5 秒；0 表示永久 */
    } else {
        api->set_mark(viewer, target, gold);
    }
}
```

- 在权威端（`GLOW_ROLE_AUTHORITY`，如 BDS 或单机房主）于游戏主线程直接同步调用实体接口（`set_mark`、`set_mark_with_ttl`、`clear_mark`、`get_mark`、`get_mark_info`、`set_auto_rule`、`clear_auto_rule`）与方块接口（`set_block_mark`、`clear_block_mark`、`get_block_mark_info`、`set_block_auto_rule`、`clear_block_auto_rule`）。
- 在远程客户端（`GLOW_ROLE_REMOTE`）等待 `ctx.sync == GLOW_SYNC_READY` 后，通过 `request_set_mark`、`request_set_mark_with_ttl`、`request_clear_mark`、`request_set_block_mark`、`request_clear_block_mark` 搭配 `poll_result` 发起异步权限请求。

---

## 架构与目录结构

```text
include/glow/api_v1.h            版本化公共 C API (glowGetApiV1 / GlowApiV1 实体与方块扩展)
src/core/                        纯 C++20 领域逻辑（颜色解析、最近 N 选择、过期脉冲 Alpha、方块轮廓分组、自动规则、同步编解码、客户端样式）
src/host/                        SQLite v5 持久化存储（实体与方块 marks/rules）、RemovalJournal、命令、CustomForm 面板与同步服务
src/mod/                         LeviLamina 模组生命周期入口、C API 导出与内存分配器
src-server/                      仅服务端运行模块
src-client/                      客户端运行时、/glowstyle 存储与 KeyInputEvent 监听、方块形状提取、RenderDragon D3D12 钩子与 1× 轮廓管线
src-client/render/shaders/       7 个 HLSL 源码文件编译为 GlowShaderBytes.inc 中的 14 个 SM 6.0 DXIL 着色器
tools/compile_shaders.ps1        Windows SDK dxc.exe 着色器编译脚本
tools/package.ps1                确定性客户端 / 服务端 ZIP 打包脚本
docs/                            SVG 矢量图标、LeviMC Showcase 清单与截图、C API 文档
tests/                           离线单测、D3D12 WARP/GPU 管线校验、BeDD 联机与 API 探针测试
```

---

## 从源码构建与离线测试

### 1. 编译着色器

需安装 Windows 10 SDK（脚本会自动定位最新 `dxc.exe`）：

```powershell
powershell -ExecutionPolicy Bypass -File tools\compile_shaders.ps1
```

### 2. 构建并打包（服务端 / 客户端）

```powershell
# 服务端构建
xmake f -y -p windows -a x64 -m release --toolchain=clang-cl --target_type=server
xmake -y
powershell -ExecutionPolicy Bypass -File tools\package.ps1 -Platform server -BuildRoot . -OutputPath dist\Glow-26.60-server-win-x64.zip

# 客户端构建
xmake f -y -p windows -a x64 -m release --toolchain=clang-cl --target_type=client
xmake -y
powershell -ExecutionPolicy Bypass -File tools\package.ps1 -Platform client -BuildRoot . -OutputPath dist\Glow-26.60-client-win-x64.zip
```

### 3. 运行离线单元测试

在配置了 VS x64 环境（`vcvars64.bat`）与 `clang-cl`（LLVM 22）的命令行中运行：

```powershell
clang-cl /nologo /std:c++20 /O2 /W4 /WX /wd4100 /EHsc /Iinclude /Isrc tests\test_core_storage_sync.cpp src\core\ColorParser.cpp src\host\MarkStorage.cpp /Fe:tests\build\test_core_storage_sync.exe /link winsqlite3.lib
.\tests\build\test_core_storage_sync.exe

clang-cl /nologo /std:c++20 /O2 /W4 /WX /wd4100 /EHsc /Iinclude /Isrc /Isrc-client tests\test_d3d12_mask.cpp src-client\render\GlowMaskPass.cpp /Fe:tests\build\test_d3d12_mask.exe /link d3d12.lib dxgi.lib d3dcompiler.lib
.\tests\build\test_d3d12_mask.exe
```

---

## 验证台账

| 验证维度 | 状态 | 实测证据与说明 |
| --- | --- | --- |
| **v1.3.0 双端构建与离线测试（方块轮廓）** | 已通过 | 使用 `xmake` + `clang-cl`（C++20，`LeviLamina 26.60.8` SDK）构建并打包 `Glow-26.60-server-win-x64.zip`（`368,837` B）与 `Glow-26.60-client-win-x64.zip`（`714,995` B）；验证导出 `glowGetApiV1`、`/PDBALTPATH:Glow.pdb` 与零本地绝对路径残留；`7` 个 HLSL 文件零 `-WX` 警告编译为 `14` 个 SM 6.0 DXIL 着色器；`test_core_storage_sync.cpp`（方块分组/6 邻接合并、Schema v5 迁移、方块配置与自动规则、C API 块扩展、同步编解码）与 `test_d3d12_mask.cpp`（**WARP** 与 **NVIDIA GeForce RTX 4060 Laptop GPU**，含 5 项方块几何/合并/透视/深度 GPU 测试及 `2560×1440` 中位数耗时：`1 target (darkEdge)` `0.053248 ms`、`32 targets (line)` `0.072704 ms`、`32 targets (darkEdge)` `0.07168 ms`、`32 targets (halo)` `0.083968 ms`、`32 targets (darkEdge + halo)` `0.083968 ms`）全部通过。 |
| **LeviLamina `26.60.14` 实机联调（`v1.3.0` 方块轮廓）** | 已通过（BDS `1.26.60.06` ↔ Client `1.26.60.05`） | 基于移除无用私有静态函数前的等价 Release 包（`368,836` B / `714,994` B）实测：非完整方块真实形状（`oak_stairs`、`oak_slab`、`chest`、`oak_fence`：`diff=4873, gold=660, cyan=400, mag=539, mint=325`）、6 邻接同色合并（`blockMerge` 开/关差值 `diff=611, gold=276`）、实体与方块混合深度前后关系及隔墙透视（`cyan=482, magenta=531`）、`block_type + range` 自动规则（`diff=3104, cyan=466`）、`blockClearOnBreak` 开关破坏行为（`on`: `gold=0` / `off`: `gold=468`）、定时到期清理（`mag=464` → `mag=0`）、`/glowstyle off`/`on` 开关统一隐藏与恢复（`mag=0` → `mag=464`）以及 BDS 正常 `stop` 退出（`ExitCode 0`）。 |
| **v1.2.0 双端构建与离线测试** | 已通过 | 使用 `xmake` + `clang-cl`（C++20，`LeviLamina 26.60.8` SDK）构建并打包 `Glow-26.60-server-win-x64.zip`（`278,072` B CI / `287,876` B 本地）与 `Glow-26.60-client-win-x64.zip`（`579,105` B CI / `593,373` B 本地）；验证导出 `glowGetApiV1`、`/PDBALTPATH:Glow.pdb` 与零本地绝对路径残留；13 个 DXIL 着色器零 `-WX` 警告编译；`test_core_storage_sync.cpp`（定时 TTL、SQLite v2/v3→v4 迁移、泛化 `auto_rules`、v1.2 `GlowApiV1`、`ClientStyleConfig` 开关与快捷键 JSON、Journal 恢复、同步编解码）与 `test_d3d12_mask.cpp`（**WARP** 及硬件 GPU，含每观察者调色板 Alpha 衰减、`widthScale` `0.5`/`2.0` 宽幅及 `haloIntensity` `0.0`/`1.0`/`2.0`）全部通过。 |
| **LeviLamina `26.60.14` 实机联调（`v1.2.0`）** | 已通过（`v1.2.0`，BDS `1.26.60.06` ↔ Client `1.26.60.05`） | 实测双端加载、定时高亮（`duration 7`：激活态 `diff=3043, magenta=1108`，到期前 2 秒呼吸衰减，自动过期清零 `magenta=0`）、泛化规则（`type=minecraft:skeleton,range=12` 5 米内 `mint=1020` / 18 米外 `mint=0`；`type=minecraft:skeleton,hp<=50` 满血 `red=0` / 受伤后 `red=1058`）、`/glowstyle off` 本地隐藏（`magenta=0`）、`/glowstyle key G` + 物理按键触发恢复（`magenta=1141`）、`/glowstyle ui` 与 `F8` 热键唤起原生 **Glow Client Settings** 图形面板（正常显示 `Outline Width Scale (percent) : 100` 与 `Halo Intensity (percent) : 100`），以及 BDS 正常 `stop` 退出（`ExitCode 0`）。 |
| **v1.1.0 双端构建与离线测试** | 已通过 | 使用 `xmake` + `clang-cl`（C++20，`LeviLamina 26.60.8` SDK）构建并打包 `Glow-26.60-server-win-x64.zip`（`156,611` B CI）与 `Glow-26.60-client-win-x64.zip`（`487,909` B CI）；验证导出 `glowGetApiV1`、`/PDBALTPATH:Glow.pdb` 与零本地绝对路径残留；13 个 DXIL 着色器零 `-WX` 警告编译；`test_core_storage_sync.cpp`（颜色解析、SQLite v2→v3 迁移、`tag_rules`、`ClientStyleConfig` JSON、Journal 恢复、同步编解码）与 `test_d3d12_mask.cpp`（**WARP** 及硬件 GPU，含 `widthScale` `0.5`/`2.0` 宽幅及 `haloIntensity` `0.0`/`1.0`/`2.0`）全部通过。 |
| **LeviLamina `26.60.14` 实机联调（`v1.1.0`）** | 已通过（`v1.1.0`，BDS `1.26.60.06` ↔ Client `1.26.60.05`） | 实测双端加载（`Glow: individual actor render hooks 0 0 held item 0`、`Glow registered client command /glowstyle`、`Glow received initial observer snapshot`）、`/glow rule set glow_boss ff33cc` 实体标签自动描边（`diff=2929`, `magenta=1085`）、`/glowstyle width 2.0`、`halo on`、`halo_intensity 1.8`、`dark_edge on` 扩展宽幅光晕渲染（`diff=20805`, `magenta=2049`）与 `client_style.json` 原子持久化、`/glowstyle reset` + `reload` 恢复、清理标签/规则恢复无描边（`magenta=0`）以及 BDS 正常 `stop` 退出（`ExitCode 0`）。 |
| **对应端联机、热重连与公共 C API** | 已通过（`v1.0.0`，BDS `1.26.60.06` ↔ Client `1.26.60.05`） | 实测入服快照同步（`Glow observer synchronization started` / `Glow received initial observer snapshot`）、退服热重连恢复（`Client snapshot log count=2`）、BDS 正常 `stop` 退出（`ExitCode 0`）；`tests/api_probe/` 实测 `GLOW_ROLE_AUTHORITY` 同步读写（`LOCAL_PASS`）及 `GLOW_ROLE_REMOTE` 跨观察者隔离（`wrongViewerDenied: true`、`REMOTE_OP_PASS`、取消 OP 后返回 `GLOW_DENIED (7)`）。 |
| **游戏内实机渲染与特殊实体** | 已通过（`v1.0.0`，`1280×720`） | 实测单机全用例（`01`–`18`：多色轮廓、遮挡、选择性清除、`darkEdge`/`halo` 四模式、隔墙逐像素零污染 `maxDelta=0`、盔甲手持去重、半透明史莱姆/隐身、第一人称自剔除与第三人称披风、32 目标上限、SQLite 重载、`GlowPoseCheck` 自定义模型），联机十六进制色与远距区块重载（`mp_01`–`mp_08`），以及 `Warden`、`AreaEffectCloud`、`Lightning`、`OminousItemSpawner`（`sp_01`–`sp_13`；效果截图见 `docs/showcase/`）。 |
| **性能表现（`2560×1440` 精美画质 + GPU 硬件耗时）** | 已实测（`v1.0.0` 实机 + `v1.1.0`/`v1.2.0` 离线 GPU） | **实机 `2560×1440` 精美画质（`v1.0.0`，32 骷髅，8× 场景 MSAA / `1×` 轮廓遮罩，`PresentMon` 15 秒采样）**：`off`（基线，`n=4`）**`311.67 FPS`**（`3.213 ms`, P95 `4.265 ms`, `GPUBusy 1.827 ms`）；`line`（`n=2`）**`250.95 FPS`**（`+0.830 ms`）；`darkEdge`（`n=2`）**`243.57 FPS`**（`+0.923 ms`）；`halo`（`n=2`）**`230.79 FPS`**（`+1.218 ms`）；`darkEdge + halo`（`n=2`）**`245.22 FPS`**（`+0.869 ms`）。<br>**离线 `2560×1440` GPU Timestamp 实测（`v1.1.0`，RTX 4060 Laptop GPU，`test_d3d12_mask.cpp`）**：`1 target (darkEdge)` **`0.059 ms`**，`32 targets (line)` **`0.082 ms`**，`32 targets (darkEdge)` **`0.083 ms`**，`32 targets (halo)` **`0.097 ms`**，`32 targets (darkEdge + halo)` **`0.097 ms`**。<br>**离线 `2560×1440` GPU Timestamp 实测（`v1.2.0`，NVIDIA GeForce RTX 4060 Laptop GPU，`test_d3d12_mask.cpp`）**：`1 target (darkEdge)` 中位数 **`0.05632 ms`**（`0.056 ms`），`32 targets (line)` **`0.077824 ms`**（`0.078 ms`），`32 targets (darkEdge)` **`0.073728 ms`**（`0.074 ms`），`32 targets (halo)` **`0.084992 ms`**（`0.085 ms`），`32 targets (darkEdge + halo)` **`0.084992 ms`**（`0.085 ms`）。 |

---

## 开源协议

本项目基于 **GNU Lesser General Public License v3.0（`LGPL-3.0-only`）** 开源，完整条款见 [`LICENSE`](LICENSE) 与 [`COPYING`](COPYING)。
