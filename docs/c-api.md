# Glow C API Reference (`glow/api_v1.h`)

Glow exports a pure C ABI (`GlowApiV1`) from `Glow.dll` via `glowGetApiV1(void)` so other native LeviLamina mods (on either Dedicated Server or Windows Client) can query and control per-observer entity and block outlines without linking against Glow's internal C++ classes or shaders.

Header location: [`include/glow/api_v1.h`](../include/glow/api_v1.h)

---

## 1. Obtaining the API Table

```c
#include "glow/api_v1.h"
#include <Windows.h>

typedef GlowApiV1 const* (*GlowGetApiV1Fn)(void);

GlowApiV1 const* tryAcquireGlowApi(void) {
    HMODULE mod = GetModuleHandleW(L"Glow.dll");
    if (!mod) {
        return NULL;
    }
    GlowGetApiV1Fn fn = (GlowGetApiV1Fn)GetProcAddress(mod, "glowGetApiV1");
    if (!fn) {
        return NULL;
    }
    GlowApiV1 const* api = fn();
    if (!api || api->version != 1 || api->size < sizeof(GlowApiV1)) {
        return NULL;
    }
    return api;
}
```

- Declare `"Glow"` as an optional or hard dependency in your mod's `manifest.json` so `Glow.dll` is loaded first.
- Always check `api != nullptr`, `api->version == 1`, and `api->size >= sizeof(GlowApiV1)` before dereferencing function pointers or extending with future minor fields.
- Never call `glowGetApiV1()` from `DllMain`; obtain it during `mod->enable()` or lazily on first game-thread use.

---

## 2. Core Data Types & Identity Mapping

| Type | Fields | How to Construct |
| --- | --- | --- |
| `GlowPlayerKeyV1` | `uint64_t first, second;` | `first = uuid.a`, `second = uuid.b` from `Player::getUuid()`. `{0, 0}` is invalid/empty in C API calls. |
| `GlowTargetKeyV1` | `uint32_t kind, reserved; uint64_t first, second;` | **Non-player actor** (`kind = GLOW_TARGET_ACTOR`): `first = static_cast<uint64_t>(actor.getOrCreateUniqueID().rawID)`, `second = 0`, `reserved = 0`.<br>**Player** (`kind = GLOW_TARGET_PLAYER`): `first = uuid.a`, `second = uuid.b`, `reserved = 0`. |
| `GlowRgbV1` | `uint8_t red, green, blue;` | Direct 8-bit sRGB color per channel. |
| `GlowContextV1` | `uint32_t role, capabilities, sync, reserved; GlowPlayerKeyV1 viewer;` | Populated by `api->get_context(&ctx)`. |

> **Important:** Do **not** pass transient `ActorRuntimeID` values or raw `Actor*` pointers as `GlowTargetKeyV1`! `first` must be the persistent `ActorUniqueID::rawID` (or player UUID) so outlines survive chunk unloads and server restarts.

---

## 3. Runtime Roles, Capabilities & Sync States

Call `api->get_context(&ctx)` to determine whether your code is executing in an authoritative world host (BDS Server or Singleplayer Client) or on a connected remote client:

| Constant | Value | Meaning |
| --- | --- | --- |
| `GLOW_ROLE_NONE` | `0` | No active world (`GLOW_NO_WORLD`). |
| `GLOW_ROLE_AUTHORITY` | `1` | Authoritative host (BDS or Singleplayer/Host client). Supports synchronous local writes. |
| `GLOW_ROLE_REMOTE` | `2` | Connected remote client replicating `ctx.viewer`'s outlines from the authority. |

Capability bitmask (`ctx.capabilities`):
- `GLOW_CAP_READ` (`1u << 0`): `get_mark` is available for authorized queries.
- `GLOW_CAP_LOCAL_WRITE` (`1u << 1`): synchronous `set_mark` / `clear_mark` are available (`GLOW_ROLE_AUTHORITY`).
- `GLOW_CAP_REMOTE_REQUEST` (`1u << 2`): asynchronous `request_set_mark` / `request_clear_mark` / `poll_result` are available (`GLOW_ROLE_REMOTE`).

Sync state (`ctx.sync`):
- `GLOW_SYNC_UNAVAILABLE` (`0`): outside world or replication inactive.
- `GLOW_SYNC_WAITING` (`1`): joined remote session, waiting for initial observer snapshot (`request_*` / replica `get_mark` return `GLOW_SYNC_PENDING`).
- `GLOW_SYNC_READY` (`2`): initial snapshot committed (`ctx.viewer` holds the authenticated local player UUID).

---

## 4. Authoritative Synchronous Example (Server / Singleplayer)

```cpp
#include "glow/api_v1.h"

void markActorForPlayer(GlowApiV1 const* api, uint64_t viewerA, uint64_t viewerB, int64_t actorUniqueRawId) {
    GlowContextV1 ctx{};
    if (api->get_context(&ctx) != GLOW_OK || !(ctx.capabilities & GLOW_CAP_LOCAL_WRITE)) {
        return;
    }

    GlowPlayerKeyV1 const viewer{viewerA, viewerB};
    GlowTargetKeyV1 const target{GLOW_TARGET_ACTOR, 0u, static_cast<uint64_t>(actorUniqueRawId), 0ull};
    GlowRgbV1 const cyan{0, 229, 255};

    uint32_t const rc = api->set_mark(viewer, target, cyan);
    // Repeated set_mark with the same color or clear_mark on an absent mark returns GLOW_OK (idempotent).
    if (rc == GLOW_OK) {
        GlowRgbV1 current{};
        if (api->get_mark(viewer, target, &current) == GLOW_OK) {
            // Active mark confirmed
        }
    }
}
```

---

## 5. Remote Client Asynchronous Example

On a connected client (`ctx.role == GLOW_ROLE_REMOTE`), only `ctx.viewer` may be queried/mutated; passing another player's `GlowPlayerKeyV1` returns `GLOW_DENIED`. Requests are validated server-side against operator (`GameDirectors`) permissions, online observer presence, and valid world target identity.

```cpp
#include "glow/api_v1.h"

uint64_t gPendingRequestId = 0;

void requestHighlightOnClient(GlowApiV1 const* api, GlowTargetKeyV1 target, GlowRgbV1 color) {
    GlowContextV1 ctx{};
    if (api->get_context(&ctx) != GLOW_OK || ctx.role != GLOW_ROLE_REMOTE || ctx.sync != GLOW_SYNC_READY) {
        return;
    }

    uint64_t reqId = 0;
    uint32_t const rc = api->request_set_mark(ctx.viewer, target, color, &reqId);
    if (rc == GLOW_QUEUED) {
        gPendingRequestId = reqId;
    }
}

void tickPollGlowRequest(GlowApiV1 const* api) {
    if (gPendingRequestId == 0) {
        return;
    }
    uint32_t terminalStatus = GLOW_OK;
    uint32_t const pollRc = api->poll_result(gPendingRequestId, &terminalStatus);
    if (pollRc == GLOW_QUEUED) {
        return; // Still waiting for authority response
    }
    gPendingRequestId = 0;

    if (pollRc == GLOW_OK) {
        // Check terminalStatus: GLOW_OK, GLOW_DENIED, GLOW_NOT_FOUND, GLOW_TIMEOUT, GLOW_SESSION_LOST, etc.
        // Note: if terminalStatus is GLOW_TIMEOUT or GLOW_SESSION_LOST, the outcome on the server is
        // indeterminate — re-check ctx.sync and get_mark() after session recovery before retrying.
    }
}
```

---

## 6. Threading & Lifecycle Rules

- **All `GlowApiV1` functions must be called on the active world's server/game thread.** Calling from a worker thread or wrong execution context returns `GLOW_WRONG_THREAD`.
- Do **not** hold pointers across mod reload/unload; re-acquire via `glowGetApiV1()` if needed during mod enable.
- `set_mark` / `clear_mark` / `get_mark` operate on explicit per-observer/per-target entity marks stored by Glow, while `set_block_mark` / `clear_block_mark` / `get_block_mark_info` operate on explicit per-observer/per-coordinate block marks. Auto-glow rules configured via `/glow rule` (`set_auto_rule`) or `/glow block rule` (`set_block_auto_rule`) serve as fallbacks when no explicit mark is present.

---

## 7. Status Codes Reference

| Symbol | Code | Meaning |
| --- | --- | --- |
| `GLOW_OK` | `0` | Success (or idempotent no-op for `set_mark` / `clear_mark`, or completed `poll_result`). |
| `GLOW_NOT_FOUND` | `1` | Mark absent (`get_mark`), target/observer not found (`request_*` terminal status), or unknown `request_id` (`poll_result`). |
| `GLOW_INVALID_ARGUMENT` | `2` | Null output pointer, zero `GlowPlayerKeyV1`, invalid `GlowTargetKeyV1.kind`, or non-zero `reserved`. |
| `GLOW_NO_WORLD` | `3` | No active world / level loaded (`get_context` itself still populates `role = GLOW_ROLE_NONE` when given a valid pointer). |
| `GLOW_WRONG_THREAD` | `4` | Invoked from a non-game/non-authority thread. |
| `GLOW_STORAGE_ERROR` | `5` | SQLite persistence/transaction failure. |
| `GLOW_QUEUED` | `6` | Remote request queued, or `poll_result` still in flight. |
| `GLOW_DENIED` | `7` | Caller lacks permission (`GameDirectors`), mismatched `viewer` on remote client, or policy rejection. |
| `GLOW_UNSUPPORTED` | `8` | Operation not supported for current role (e.g., `set_mark` called on `GLOW_ROLE_REMOTE`). |
| `GLOW_SYNC_PENDING` | `9` | Remote session has not finished initial observer snapshot synchronization yet. |
| `GLOW_BUSY` | `10` | Remote pending request queue is temporarily full. |
| `GLOW_SESSION_LOST` | `11` | Remote session disconnected before confirmation (outcome indeterminate). |
| `GLOW_TIMEOUT` | `12` | Remote request timed out awaiting authority acknowledgment (outcome indeterminate). |

---

## 8. v1.2+ Backward-Compatible Extensions (Entities & Blocks)

Glow `1.2.0`+ preserves the initial `64`-byte (`GLOW_API_V1_0_MIN_SIZE`) prefix of `GlowApiV1` and appends optional trailing function pointers for timed entity marks, entity auto-rules, and block outlines. Consumers compiled against newer headers must guard trailing fields with `GLOW_API_V1_HAS_FIELD(api, field)`:

```c
#include "glow/api_v1.h"

void markSkeletonWhenLowHp(GlowApiV1 const* api, GlowPlayerKeyV1 viewer, GlowTargetKeyV1 target) {
    GlowRgbV1 red = {255, 48, 48};

    if (GLOW_API_V1_HAS_FIELD(api, set_mark_with_ttl)) {
        /* 5-second timed mark (0 = permanent) */
        api->set_mark_with_ttl(viewer, target, red, 5000);
    }

    if (GLOW_API_V1_HAS_FIELD(api, get_mark_info)) {
        GlowMarkInfoV1 info = {0};
        if (api->get_mark_info(viewer, target, &info) == GLOW_OK) {
            /* info.color holds RGB; info.remaining_ms is 0 if permanent */
        }
    }

    if (GLOW_API_V1_HAS_FIELD(api, set_auto_rule)) {
        GlowAutoRuleV1 rule = {0};
        rule.size           = sizeof(rule);
        rule.viewer         = (GlowPlayerKeyV1){0, 0}; /* {0, 0} = all observers */
        rule.entity_type    = "minecraft:skeleton";
        rule.max_distance   = 12.0f; /* (0, 1024]; 0 disables range filter */
        rule.max_health_pct = 50;    /* [1, 100]; 0 disables HP filter */
        rule.color          = red;
        api->set_auto_rule(&rule);
    }

    if (GLOW_API_V1_HAS_FIELD(api, set_block_mark)) {
        GlowBlockPosV1 pos = {0, 10, 64, 10}; /* dimension: 0=overworld, 1=nether, 2=the_end */
        GlowRgbV1      gold = {255, 200, 40};
        api->set_block_mark(viewer, pos, gold, 0);
    }

    if (GLOW_API_V1_HAS_FIELD(api, set_block_auto_rule)) {
        GlowBlockAutoRuleV1 blockRule = {0};
        blockRule.size         = sizeof(blockRule);
        blockRule.viewer       = (GlowPlayerKeyV1){0, 0}; /* {0, 0} = all observers */
        blockRule.block_type   = "minecraft:chest";
        blockRule.max_distance = 16.0f; /* (0, 48]; 0 uses default 16 on set */
        blockRule.color        = (GlowRgbV1){0, 229, 255};
        api->set_block_auto_rule(&blockRule);
    }
}
```

### Extended Structs & Functions

- **`GLOW_API_V1_HAS_FIELD(api, field)`**: Evaluates non-zero only when `api != NULL`, `api->version == 1u`, and `api->size >= offsetof(GlowApiV1, field) + sizeof(api->field)`.
- **`GlowMarkInfoV1`**: `{ GlowRgbV1 color; uint8_t reserved[5]; uint64_t remaining_ms; }` (`remaining_ms == 0` indicates a permanent mark with no expiration).
- **`GlowAutoRuleV1`**: `{ uint32_t size; uint32_t max_health_pct; GlowPlayerKeyV1 viewer; char const* tag; char const* entity_type; float max_distance; GlowRgbV1 color; uint8_t reserved; }`. Callers must set `size = sizeof(GlowAutoRuleV1)`, `reserved = 0`, and supply at least one non-empty selector (`tag`, `entity_type`, `max_distance > 0`, or `max_health_pct > 0`). Pass `{0, 0}` for `viewer` to target all observers.
- **`GlowBlockPosV1`**: `{ int32_t dimension; int32_t x; int32_t y; int32_t z; }` where `dimension` uses `0 = overworld`, `1 = nether`, `2 = the_end`.
- **`GlowBlockAutoRuleV1`**: `{ uint32_t size; uint32_t reserved; GlowPlayerKeyV1 viewer; char const* block_type; float max_distance; GlowRgbV1 color; uint8_t reserved_pad; }`. Callers must set `size = sizeof(GlowBlockAutoRuleV1)`, `reserved = 0`, `reserved_pad = 0`, and a non-empty `block_type` (e.g. `"minecraft:chest"` or `"diamond_ore"`). `max_distance` is in `(0, 48]`; `0` selects the default `16`-block radius on `set_block_auto_rule` or matches all radii for `block_type` on `clear_block_auto_rule`. Pass `{0, 0}` for `viewer` to target all observers.
- **`set_mark_with_ttl(viewer, target, color, duration_ms)`**: Sets an authoritative entity mark expiring after `duration_ms` milliseconds (`0` for permanent).
- **`get_mark_info(viewer, target, out_info)`**: Reads an entity mark color and remaining lifetime (`remaining_ms`). Supported on authoritative hosts and for the authenticated `ctx.viewer` on synced remote clients.
- **`request_set_mark_with_ttl(viewer, target, color, duration_ms, out_request_id)`**: Asynchronous remote client equivalent of `request_set_mark` with millisecond TTL (`0` for permanent), polled via `poll_result`.
- **`set_auto_rule(rule)` / `clear_auto_rule(rule)`**: Adds/updates or removes an authoritative entity auto-glow rule stored in SQLite (`schema v5`). Both functions require `GLOW_ROLE_AUTHORITY` (`GLOW_UNSUPPORTED` on remote clients).
- **`set_block_mark(viewer, pos, color, duration_ms)`**: Sets an authoritative block outline mark at `pos` with optional millisecond TTL (`0` for permanent). Requires `GLOW_ROLE_AUTHORITY`.
- **`clear_block_mark(viewer, pos)`**: Clears an explicit block outline mark at `pos` for `viewer`. Requires `GLOW_ROLE_AUTHORITY`.
- **`get_block_mark_info(viewer, pos, out_info)`**: Reads the active resolved block outline mark color and remaining lifetime (`remaining_ms`) at `pos`. Supported on authoritative hosts and for the authenticated `ctx.viewer` on synced remote clients (respecting explicit marks and block auto-rules).
- **`request_set_block_mark(viewer, pos, color, duration_ms, out_request_id)` / `request_clear_block_mark(viewer, pos, out_request_id)`**: Asynchronous remote client block outline mutations (`GameDirectors` permission required server-side), polled via `poll_result`.
- **`set_block_auto_rule(rule)` / `clear_block_auto_rule(rule)`**: Adds/updates or removes an authoritative block auto-glow rule (`block_type` + `max_distance` up to `48` blocks) stored in SQLite (`schema v5`). Requires `GLOW_ROLE_AUTHORITY` (`GLOW_UNSUPPORTED` on remote clients).
