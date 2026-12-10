# Changelog

All notable changes to Glow are documented in this file.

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
  - Added Simplified Chinese README ([`README.zh-Hans.md`](README.zh-Hans.md)) with bidirectional language links.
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
