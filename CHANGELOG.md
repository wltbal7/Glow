# Changelog

All notable changes to Glow are documented in this file.

## [1.3.0] - 2026-12-11

### Added
- **Real-Shape Block Outlines & Same-Color Merging**:
  - Added full block shape fitting (`oak_stairs`, `oak_slab`, `chest`, `oak_fence`, etc.) and 6-connected adjacent same-color outer silhouette merging (`blockMerge`, enabled by default).
  - Added coordinate and region commands (`/glow block set|clear|fill|clear_area|clear_all`), `block_type` + `range` auto-glow rules (`/glow block rule set|clear|clear_all|list`, default range `16`, max `48`), and configurable break cleanup (`/glow config blockMerge|blockClearOnBreak on|off`).
  - Unified block outlines with entities across X-Ray through-wall visibility, depth ordering, dark edge, outer halo, `duration` expiry, and `/glowstyle` (`F7`/`F8`) local controls.
  - Added `BlockMaskVS.hlsl` (`7` HLSL source files compiled into `14` SM 6.0 DXIL shaders) and SQLite `schema v5` with automatic migration from `v2`/`v3`/`v4`.
- **Backward-Compatible `GlowApiV1` Block Extensions**:
  - Added `GlowBlockPosV1`, `GlowBlockAutoRuleV1`, `set_block_mark`, `clear_block_mark`, `get_block_mark_info`, `request_set_block_mark`, `request_clear_block_mark`, `set_block_auto_rule`, and `clear_block_auto_rule` (guarded by `GLOW_API_V1_HAS_FIELD`).

### Changed
- Switched default GitHub `README.md` to Simplified Chinese while maintaining bilingual navigation via [`README.en.md`](README.en.md), and updated `lip.toml` description to Simplified Chinese.

## [1.2.0] - 2026-12-11

### Added
- **Timed Entity Outlines & Final-2s Pulse Animation**:
  - Extended `/glow set <targets> <color> [players <observers>] [duration <seconds>]` with SQLite-persisted millisecond deadlines, O(1) earliest-expiry server purge scheduling, and automatic observer removal on expiration.
  - Added client-side 2-second pre-expiry pulse fade (`computeExpiryPulseAlpha`) encoded in HLSL composite bits `25..31` per owner without high-frequency network traffic.
- **Client Local Toggle, Hotkeys & Graphical Settings UI (`/glowstyle`)**:
  - Added `/glowstyle on|off|toggle|ui|key <name|none>|ui_key <name|none>` persisted in `mods/Glow/config/client_style.json`.
  - Added `ll::event::input::KeyInputEvent` bindings (defaults: `F7` to toggle outlines locally with HUD actionbar confirmation; `F8` to open settings UI) active during HUD gameplay without affecting chat or menus.
  - Added native `ll::form::CustomForm` panel (`Glow Client Settings`) usable directly in both Singleplayer and Glow-enabled BDS Multiplayer without requiring OP permission.
- **Generalized Auto-Glow Rule Engine (`schema v4`)**:
  - Extended `/glow rule` with `type`, `tag`, `range <blocks>`, `hp <max_hp>`, `clear_type`, and `clear_all`, supporting composite filters (`tag` + `type` + distance + HP threshold).
  - Upgraded SQLite persistence to `user_version=4` (`auto_rules` table and `marks.expires_at_ms`) with automatic zero-data-loss migration from v2 and v3 worlds.
  - Deterministic rule precedence: explicit marks > viewer-scoped rules > global rules > higher specificity > lexicographical rule key.
- **Backward-Compatible `GlowApiV1` Extensions**:
  - Preserved `GLOW_API_V1_0_MIN_SIZE` (`64` bytes) and added `GLOW_API_V1_HAS_FIELD(api, field)` feature detection alongside `GlowMarkInfoV1`, `GlowAutoRuleV1`, `set_mark_with_ttl`, `get_mark_info`, `request_set_mark_with_ttl`, `set_auto_rule`, and `clear_auto_rule`.
- **Community & CI Tooling**:
  - Added `.github/ISSUE_TEMPLATE/` (`bug_report.yml`, `version_support.yml`, `config.yml`) and enabled GitHub Discussions.
  - Updated CI build & release workflows to log exact packaged ZIP and DLL byte sizes and SHA-256 digests.

## [1.1.0] - 2026-12-10

### Added
- **Entity Tag Auto-Glow Rules (`/glow rule`)**:
  - Added `/glow rule set <tag> <color> [players <observers>]`, `/glow rule clear <tag> [players <observers>]`, and `/glow rule list`.
  - Added SQLite schema v3 `tag_rules` persistence with automatic migration from v2 databases (preserving existing marks and settings).
  - Precedence rules: explicit per-observer target marks override viewer-scoped tag rules, which override global wildcard tag rules; multiple matching tags on an entity resolve deterministically in lexicographical tag order.
- **Client Persistent Extended Outline Style (`/glowstyle`)**:
  - Added local client configuration persisted atomically to `mods/Glow/config/client_style.json`.
  - Added `/glowstyle [show | width <0.5..2.0> | halo_intensity <0.0..2.0> | dark_edge <auto|on|off> | halo <auto|on|off> | reload | reset]` available locally on the client without OP permission (with automatic re-registration after multiplayer `loadRemoteCommands`).
  - Added split HLSL composite shader permutations (`outlinePixel*Wide`) supporting scaled outline widths up to `2.0x` (6-pixel radius) and smooth `haloIntensity` scaling (`0.0..2.0`) while keeping default-width shader performance optimal (8 PSOs / 13 compiled DXIL shaders).
- **Compatibility & Verification**:
  - Verified live compatibility on `LeviLamina 26.60.14` (`BDS 1.26.60.06` <-> `Client 1.26.60.05`) covering `/glow rule`, `/glowstyle` extended wide+halo rendering, `client_style.json` persistence/reset, and clean server shutdown.
- **Documentation, Branding & Automation**:
  - Added [`docs/c-api.md`](docs/c-api.md) complete C ABI guide and minimal quickstart for `glowGetApiV1`.
  - Added custom vector SVG icon ([`docs/logo.svg`](docs/logo.svg)) and LeviMC showcase assets ([`docs/showcase/`](docs/showcase/showcase.json)).
  - Added Simplified Chinese README (`README.zh-Hans.md`, later promoted to default [`README.md`](README.md)) with bidirectional language links.
  - Added GitHub Actions CI ([`.github/workflows/build.yml`](.github/workflows/build.yml)) and automated Release pipeline ([`.github/workflows/release.yml`](.github/workflows/release.yml)).

### Changed
- Changed project license from `CC0-1.0` to **GNU Lesser General Public License v3.0 (`LGPL-3.0`)** with companion `COPYING`.
- Updated `tools/compile_shaders.ps1` to auto-discover the newest installed Windows 10 SDK `dxc.exe` when the pinned path is absent.
- Updated `lip.toml` to `1.1.0` with the versioned `docs/logo.svg` URL.

## [1.0.0] - 2026-12-10

### Added
- Initial public release targeting Minecraft Bedrock `1.26.60` (`BDS 1.26.60.06` & `Client 1.26.60.05`) on `LeviLamina 26.60.8`.
- Authoritative per-observer entity outline marking via `/glow set|clear|config` with SQLite persistence and ordered delta synchronization.
- Hex RGB color inputs (`"#RRGGBB"`, `0xRRGGBB`, `RRGGBB`) alongside 30 named colors.
- RenderDragon D3D12 offscreen `1×` non-MSAA capture + 8×8 tile-queued outline pipeline supporting `darkEdge`, `halo`, multi-color depth occlusion, through-wall silhouettes, `Warden`, `AreaEffectCloud`, `Lightning`, and `OminousItemSpawner`.
- Exported versioned C API (`glowGetApiV1` / `GlowApiV1`) for server and remote client integrations.
