#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * World-scoped player identity.
 * Obtain from Player::getUuid() (first = uuid.a, second = uuid.b) in the active world.
 * Both halves zero represents an invalid/empty player identity.
 */
typedef struct GlowPlayerKeyV1 {
    uint64_t first;
    uint64_t second;
} GlowPlayerKeyV1;

/**
 * World-scoped target entity identity.
 * - For non-player actors (GLOW_TARGET_ACTOR = 1): first = (uint64_t)Actor::getOrCreateUniqueID().rawID,
 *   second = 0. Valid for the active world across chunk unloads and restarts until permanent removal.
 * - For players (GLOW_TARGET_PLAYER = 2): first = uuid.a, second = uuid.b.
 * - reserved must be zero.
 * Do not pass transient runtime IDs or engine pointers across API calls or into persistent storage.
 */
typedef struct GlowTargetKeyV1 {
    uint32_t kind;
    uint32_t reserved;
    uint64_t first;
    uint64_t second;
} GlowTargetKeyV1;

typedef struct GlowRgbV1 {
    uint8_t red;
    uint8_t green;
    uint8_t blue;
} GlowRgbV1;

typedef struct GlowMarkInfoV1 {
    GlowRgbV1 color;
    uint8_t   reserved[5];
    /* Remaining lifetime in milliseconds. 0 indicates a permanent mark with no expiry. */
    uint64_t  remaining_ms;
} GlowMarkInfoV1;

typedef struct GlowAutoRuleV1 {
    /* Must be set to sizeof(GlowAutoRuleV1). */
    uint32_t        size;
    /* Maximum HP percentage filter in [1, 100]; 0 disables HP filtering. */
    uint32_t        max_health_pct;
    /* Observer player UUID, or {0, 0} for a wildcard rule applying to all observers. */
    GlowPlayerKeyV1 viewer;
    /* Optional entity tag name (UTF-8, NULL or "" to omit). */
    char const*     tag;
    /* Optional entity type identifier (e.g. "minecraft:skeleton", NULL or "" to omit). */
    char const*     entity_type;
    /* Maximum distance in blocks in (0, 1024]; 0 disables range filtering. */
    float           max_distance;
    /* Color used for set_auto_rule; ignored by clear_auto_rule. */
    GlowRgbV1       color;
    uint8_t         reserved;
} GlowAutoRuleV1;

/**
 * World-scoped block coordinate.
 * dimension: 0 = overworld, 1 = nether, 2 = the_end.
 */
typedef struct GlowBlockPosV1 {
    int32_t dimension;
    int32_t x;
    int32_t y;
    int32_t z;
} GlowBlockPosV1;

typedef struct GlowBlockAutoRuleV1 {
    /* Must be set to sizeof(GlowBlockAutoRuleV1). */
    uint32_t        size;
    uint32_t        reserved;
    /* Observer player UUID, or {0, 0} for a wildcard rule applying to all observers. */
    GlowPlayerKeyV1 viewer;
    /* Block type identifier (e.g. "minecraft:chest" or "diamond_ore"). */
    char const*     block_type;
    /* Maximum scan distance in blocks in (0, 48]; 0 uses the default 16-block radius on set,
     * or matches all radii for block_type on clear_block_auto_rule. */
    float           max_distance;
    /* Color used for set_block_auto_rule; ignored by clear_block_auto_rule. */
    GlowRgbV1       color;
    uint8_t         reserved_pad;
} GlowBlockAutoRuleV1;

enum {
    GLOW_TARGET_ACTOR  = 1,
    GLOW_TARGET_PLAYER = 2
};

enum {
    GLOW_OK               = 0,
    GLOW_NOT_FOUND        = 1,
    GLOW_INVALID_ARGUMENT = 2,
    GLOW_NO_WORLD         = 3,
    GLOW_WRONG_THREAD     = 4,
    GLOW_STORAGE_ERROR    = 5,
    GLOW_QUEUED           = 6,
    GLOW_DENIED           = 7,
    GLOW_UNSUPPORTED      = 8,
    GLOW_SYNC_PENDING     = 9,
    GLOW_BUSY             = 10,
    GLOW_SESSION_LOST     = 11,
    GLOW_TIMEOUT          = 12
};

enum {
    GLOW_ROLE_NONE      = 0,
    GLOW_ROLE_AUTHORITY = 1,
    GLOW_ROLE_REMOTE    = 2
};

enum {
    GLOW_CAP_READ           = 1u << 0,
    GLOW_CAP_LOCAL_WRITE    = 1u << 1,
    GLOW_CAP_REMOTE_REQUEST = 1u << 2
};

enum {
    GLOW_SYNC_UNAVAILABLE = 0,
    GLOW_SYNC_WAITING     = 1,
    GLOW_SYNC_READY       = 2
};

enum {
    GLOW_API_V1_0_MIN_SIZE = 64u
};

#define GLOW_API_V1_HAS_FIELD(api, field) \
    ((api) != NULL && (api)->version == 1u && (api)->size >= (offsetof(GlowApiV1, field) + sizeof((api)->field)))

typedef struct GlowContextV1 {
    uint32_t role;
    uint32_t capabilities;
    uint32_t sync;
    uint32_t reserved;
    /* Authenticated viewer identity in a remote session. Zero on local authority or outside a world. */
    GlowPlayerKeyV1 viewer;
} GlowContextV1;

typedef struct GlowApiV1 {
    uint32_t version;
    uint32_t size;

    /* Synchronous local authority mutations. Must be called on the active world's server/game thread.
     * Repeating the same color or clearing an absent mark succeeds as a no-op (GLOW_OK). */
    uint32_t (*set_mark)(GlowPlayerKeyV1 viewer, GlowTargetKeyV1 target, GlowRgbV1 color);
    uint32_t (*clear_mark)(GlowPlayerKeyV1 viewer, GlowTargetKeyV1 target);

    /* Query current mark for (viewer, target).
     * On a remote client, only queries matching the local authenticated viewer's synced replica are allowed. */
    uint32_t (*get_mark)(GlowPlayerKeyV1 viewer, GlowTargetKeyV1 target, GlowRgbV1* out_color);

    /* Check api->size before reading fields beyond the V1 prefix (GLOW_API_V1_HAS_FIELD). */
    uint32_t (*get_context)(GlowContextV1* out_context);

    /* Asynchronous remote mutations. Returns GLOW_QUEUED and assigns *out_request_id on acceptance.
     * The authority validates sender permission (GameDirectors), online viewer, and world target. */
    uint32_t (*request_set_mark)(GlowPlayerKeyV1 viewer, GlowTargetKeyV1 target, GlowRgbV1 color, uint64_t* out_request_id);
    uint32_t (*request_clear_mark)(GlowPlayerKeyV1 viewer, GlowTargetKeyV1 target, uint64_t* out_request_id);

    /* Polls an asynchronous request ID.
     * Returns GLOW_OK and writes terminal status to *out_status once committed/rejected.
     * Returns GLOW_QUEUED while still in flight.
     * Note: GLOW_TIMEOUT or GLOW_SESSION_LOST means outcome is indeterminate; re-sync and read before retrying. */
    uint32_t (*poll_result)(uint64_t request_id, uint32_t* out_status);

    /* --- Glow v1.2+ backward-compatible extensions (guard with GLOW_API_V1_HAS_FIELD) --- */

    /* Sets a mark with an optional TTL in milliseconds (0 = permanent). Authoritative host only. */
    uint32_t (*set_mark_with_ttl)(
        GlowPlayerKeyV1 viewer,
        GlowTargetKeyV1 target,
        GlowRgbV1       color,
        uint64_t        duration_ms
    );

    /* Queries current mark color and remaining TTL in milliseconds (0 = permanent). */
    uint32_t (*get_mark_info)(
        GlowPlayerKeyV1 viewer,
        GlowTargetKeyV1 target,
        GlowMarkInfoV1* out_info
    );

    /* Requests setting a mark with an optional TTL (0 = permanent) from a connected remote client. */
    uint32_t (*request_set_mark_with_ttl)(
        GlowPlayerKeyV1 viewer,
        GlowTargetKeyV1 target,
        GlowRgbV1       color,
        uint64_t        duration_ms,
        uint64_t*       out_request_id
    );

    /* Adds or updates an authoritative auto-glow rule (tag / type / range / hp<=). Authoritative host only. */
    uint32_t (*set_auto_rule)(GlowAutoRuleV1 const* rule);

    /* Removes a matching authoritative auto-glow rule. Authoritative host only. */
    uint32_t (*clear_auto_rule)(GlowAutoRuleV1 const* rule);

    /* --- Block outline extensions (guard with GLOW_API_V1_HAS_FIELD) --- */

    /* Sets an explicit block outline mark with optional TTL in milliseconds (0 = permanent). Authority only. */
    uint32_t (*set_block_mark)(
        GlowPlayerKeyV1 viewer,
        GlowBlockPosV1  pos,
        GlowRgbV1       color,
        uint64_t        duration_ms
    );

    /* Clears an explicit block outline mark for (viewer, pos). Authoritative host only. */
    uint32_t (*clear_block_mark)(GlowPlayerKeyV1 viewer, GlowBlockPosV1 pos);

    /* Queries current resolved block outline mark color and remaining TTL (0 = permanent). */
    uint32_t (*get_block_mark_info)(
        GlowPlayerKeyV1 viewer,
        GlowBlockPosV1  pos,
        GlowMarkInfoV1* out_info
    );

    /* Requests setting a block outline mark from a connected remote client (GameDirectors). */
    uint32_t (*request_set_block_mark)(
        GlowPlayerKeyV1 viewer,
        GlowBlockPosV1  pos,
        GlowRgbV1       color,
        uint64_t        duration_ms,
        uint64_t*       out_request_id
    );

    /* Requests clearing a block outline mark from a connected remote client (GameDirectors). */
    uint32_t (*request_clear_block_mark)(
        GlowPlayerKeyV1 viewer,
        GlowBlockPosV1  pos,
        uint64_t*       out_request_id
    );

    /* Adds or updates an authoritative block auto-glow rule (block_type + range). Authoritative host only. */
    uint32_t (*set_block_auto_rule)(GlowBlockAutoRuleV1 const* rule);

    /* Removes matching authoritative block auto-glow rule(s). Authoritative host only. */
    uint32_t (*clear_block_auto_rule)(GlowBlockAutoRuleV1 const* rule);
} GlowApiV1;

#if defined(_WIN32) && defined(GLOW_EXPORT_API)
__declspec(dllexport)
#endif
GlowApiV1 const* glowGetApiV1(void);

#ifdef __cplusplus
}
#endif
