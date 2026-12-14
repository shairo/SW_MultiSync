#ifndef SWMOD_H_INCLUDED
#define SWMOD_H_INCLUDED

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if !defined(_WIN64) || !(defined(_M_X64) || defined(__x86_64__))
#error SWMOD requires Windows x64
#endif

#define SWMOD_CALL __cdecl
#if defined(SWMOD_BUILD_DLL)
#define SWMOD_EXPORT __declspec(dllexport)
#else
#define SWMOD_EXPORT
#endif

#define SWMOD_ABI_MAJOR 1u
#define SWMOD_ABI_MINOR 0u

/* Constants use fixed-width storage at the ABI boundary. */
typedef int32_t SwResult;
#define SWMOD_OK                 ((SwResult) 0)
#define SWMOD_E_INVALID          ((SwResult)-1)
#define SWMOD_E_UNSUPPORTED      ((SwResult)-2)
#define SWMOD_E_ABI              ((SwResult)-3)
#define SWMOD_E_PHASE            ((SwResult)-4)
#define SWMOD_E_CONFLICT         ((SwResult)-5)
#define SWMOD_E_LIMIT            ((SwResult)-6)
#define SWMOD_E_NOT_FOUND        ((SwResult)-7)
#define SWMOD_E_NO_TEMPLATE      ((SwResult)-8)
#define SWMOD_E_IDLE             ((SwResult)-9)
#define SWMOD_E_HEAVY_NOT_ZERO   ((SwResult)-10)
#define SWMOD_E_OLD              ((SwResult)-11)
#define SWMOD_E_INTERNAL         ((SwResult)-12)

#define SWMOD_CAP_EXTERNAL      UINT64_C(0x01)
#define SWMOD_CAP_APPEARANCE    UINT64_C(0x02)
#define SWMOD_CAP_BODY_POSE     UINT64_C(0x04)

#define SWMOD_REMOVE_PEER        1u
#define SWMOD_REMOVE_WORLD       2u
#define SWMOD_RESET_REWIND       1u
#define SWMOD_RESET_WRAP         2u

#define SWMOD_CFG_BOOL           1u
#define SWMOD_CFG_I32            2u
#define SWMOD_CFG_F64            3u
#define SWMOD_CFG_SHOW           1u
#define SWMOD_CFG_INITIAL        1u
#define SWMOD_CFG_SET            2u
#define SWMOD_CFG_RELOAD         3u

#define SWMOD_VALUE_BOOL         1u
#define SWMOD_VALUE_I64          2u
#define SWMOD_VALUE_U64          3u
#define SWMOD_VALUE_F64          4u
#define SWMOD_VALUE_TEXT         5u
#define SWMOD_VALUE_U64_ARRAY    6u

#define SWMOD_VIEW_CLEAR         0u
#define SWMOD_VIEW_FOLLOW        1u
#define SWMOD_VIEW_WORLD         2u
#define SWMOD_VIEW_SELF_OFFSET   3u

#define SWMOD_LOG_INFO           1u
#define SWMOD_LOG_WARNING        2u
#define SWMOD_LOG_ERROR          3u

#define SWMOD_MAX_IPC_BYTES      65536u
#define SWMOD_MAX_MODS           16u
#define SWMOD_MAX_COMMANDS       16u  /* Per MOD. */
#define SWMOD_MAX_CONFIG_KEYS    16u  /* Per MOD. */
#define SWMOD_MAX_STATUS_ROWS    16u  /* Per MOD. */

/*
 * ABI layout: Windows x64, MS layout, alignment at most 8 bytes;
 * IEEE-754 binary32/binary64; no compiler-specific C++ data crosses the ABI.
 * Every structure starts with a byte size. Set it to sizeof(the supplied
 * structure). A reader uses only fields present in the supplied size.
 * Initialise unused fields and reserved bits to zero.
 *
 * All tick fields are game world ticks within a generation, not milliseconds,
 * client render ticks or WebMap tc. Compare nearby ticks by signed 32-bit
 * difference. A host world-reset event is the boundary between generations.
 *
 * All string lengths count UTF-8 bytes, excluding a terminator. Embedded NUL
 * is invalid. An empty string is {sizeof(SwText), 0, NULL}. The receiver may
 * copy during the call. Storage is borrowed for that call only, except for
 * the host API table and contexts whose lifetimes are stated below.
 *
 * All callbacks, including init and shutdown, run with the host state lock
 * on the calling host thread. A MOD must return promptly. Do not wait,
 * start worker threads, send IPC back to the host, or let exceptions escape.
 * Host calls are synchronous and legal only from the active callback on
 * that same thread, with its own context. Copy any data needed later.
 */
#pragma pack(push, 8)

typedef struct SwText {
    uint32_t size;
    uint32_t bytes;
    const char *data;
} SwText;

typedef struct SwWorldTick {
    uint32_t size;
    uint32_t known;             /* 0 before the first clock sample, else 1. */
    uint32_t tick;              /* 0 is a valid world tick when known == 1. */
    uint32_t reserved;
    uint64_t generation;       /* Starts at 1, increases on world reset. */
} SwWorldTick;

typedef struct SwWorldReset {
    uint32_t size;
    uint32_t reason;            /* SWMOD_RESET_*. */
    uint32_t previous_tick;
    uint32_t new_tick;
    uint64_t generation;       /* New generation, already visible to queries. */
} SwWorldReset;

typedef struct SwGamePose {
    uint32_t size;
    uint32_t vehicle_id;        /* Game vehicle ID, not spawn group ID. */
    uint64_t peer_id;           /* SteamID64 of this original recipient. */
    uint32_t tick;              /* Tick of the original msgType 18. */
    uint16_t x_ticks;           /* Raw X. Usable for relay when 1..720. */
    uint16_t body_count;        /* Exact native body count. */
    uint16_t heavy_index;       /* Zero-based body index in that vehicle. */
    uint8_t flag;               /* Raw msgType 18 flag. */
    uint8_t idle;               /* 1 if X is outside 1..720; relay classification. */
    double position_m[3];      /* Heavy body, game world X/Y/Z, +Y is up. */
    float native_q[4];         /* Four f32 in original wire order, unchanged. */
} SwGamePose;

typedef struct SwVehicleRemoved {
    uint32_t size;
    uint32_t vehicle_id;
    uint32_t scope;             /* PEER for 0x2C; WORLD for 0x38. */
    uint32_t tick;              /* Tick of the original type-8 frame. */
    uint64_t peer_id;           /* Recipient carrying the record, in either scope. */
} SwVehicleRemoved;

typedef struct SwVehicleInfo {
    uint32_t size;              /* Caller sets output capacity. */
    uint32_t vehicle_id;
    uint32_t has_template;      /* 1 when relay history and template are usable. */
    uint32_t idle;              /* Most recently observed native entry's idle state. */
    uint32_t native_tick;       /* Highest native pose tick retained for this vehicle. */
    uint16_t body_count;        /* Shape of the most recently observed native entry. */
    uint16_t heavy_index;
} SwVehicleInfo;

typedef struct SwExternalPose {
    uint32_t size;
    uint32_t vehicle_id;
    uint32_t tick;              /* Sample's world tick. v1 feed requires nonzero. */
    int32_t gap_ticks;          /* Sample interval. Host clamps to 1..720. */
    double position_m[3];      /* World X/Y/Z, metres; pose of body index 0. */
    float native_q[4];         /* Unit quaternion, msgType 18 wire order. */
} SwExternalPose;

typedef struct SwExternalCounters {
    uint32_t size;              /* Caller sets output capacity. */
    uint32_t reserved;
    uint64_t samples;          /* Samples accepted by the relay. */
    uint64_t no_template;
    uint64_t idle;
    uint64_t heavy_not_zero;
    uint64_t old;
    uint64_t dropped;
    uint64_t gone;             /* Suppressed for a peer too long without native data. */
    uint64_t stale;
    uint64_t handback;         /* Native history restarted on source handback. */
    uint64_t empty_stops;      /* Host-wide, unlike the other counters here. */
} SwExternalCounters;

/*
 * 仮: 本体が SWMOD_CAP_APPEARANCE / SWMOD_CAP_BODY_POSE を出すまで、これらの構造体の
 * 意味は確定しない。機能を実装するときに変わることがある。
 *
 * Appearance/body requests use mathematical xyzw, independent of wire order.
 * q is unit length, with Hamilton product; R(q) maps local axes to parent
 * axes using q*v*conjugate(q). Position is in the game's X/Y/Z basis, in metres.
 * The host converts to/from wire order when these capabilities are implemented.
 */
typedef struct SwTransform {
    uint32_t size;
    uint32_t reserved;
    double position_m[3];
    float q_xyzw[4];
} SwTransform;

typedef struct SwAppearance {
    uint32_t size;
    uint32_t vehicle_id;        /* Vehicle whose heavy body is shown differently. */
    uint32_t mode;              /* SWMOD_VIEW_*. */
    uint32_t target_id;         /* FOLLOW only; distinct vehicle. */
    uint32_t expires_tick;      /* Exclusive world deadline; unused for CLEAR. */
    uint32_t reserved;
    SwTransform transform;     /* WORLD: absolute heavy pose.
                                 * FOLLOW: translation in target local axes,
                                 *         rotation relative to target.
                                 * SELF_OFFSET: world translation, rotation
                                 *              relative to own unmodified pose.
                                 * CLEAR: ignored. */
    double world_offset_m[3];  /* FOLLOW only, added after rotating local offset. */
    double trail_m;            /* FOLLOW only, >= 0; subtract along travel direction
                                 * from the target's last two continuous samples.
                                 * No reliable direction means zero trail. */
} SwAppearance;

typedef struct SwBodyPose {
    uint32_t size;
    uint32_t vehicle_id;
    uint32_t sample_tick;       /* World tick of the measured transform. */
    uint32_t expires_tick;      /* Exclusive world deadline. Unused for clear. */
    uint16_t body_index;        /* Zero-based, distinct from reference_index. */
    uint16_t reference_index;   /* Reference body, e.g. body 0 for bp. */
    uint32_t reserved;
    SwTransform relative;       /* Body origin/rotation in reference body axes.
                                 * For a clear request only vehicle/body identify it. */
} SwBodyPose;

typedef struct SwConfigDef {
    uint32_t size;
    uint32_t type;              /* SWMOD_CFG_*. Values always cross as double. */
    uint32_t flags;             /* SWMOD_CFG_SHOW displays an editor in the GUI. */
    uint32_t reserved;
    SwText key;                 /* Local name. Host exposes <mod_id>.<key>. */
    SwText label_en;
    SwText label_ja;
    SwText help_en;
    SwText help_ja;
    SwText legacy_root_key;     /* Optional old unsectioned INI key, read fallback. */
    double default_value;
    double min_value;
    double max_value;          /* Inclusive; bool uses 0 and 1. */
} SwConfigDef;

typedef struct SwConfigChange {
    uint32_t size;
    uint32_t reason;            /* SWMOD_CFG_INITIAL, SET or RELOAD. */
    SwText key;                 /* Local name. */
    double value;              /* Effective value after host validation. */
} SwConfigChange;

typedef struct SwStatusRow {
    uint32_t size;
    uint32_t reserved;
    SwText key;                 /* Local stable row ID; registration order is UI order. */
    SwText label_en;
    SwText label_ja;
} SwStatusRow;

typedef struct SwValue {
    uint32_t size;
    uint32_t type;              /* SWMOD_VALUE_*; use only the indicated member. */
    int64_t i64;               /* I64 or BOOL (0/1). */
    uint64_t u64;
    double f64;                /* Finite number. */
    SwText text;
    const uint64_t *u64_items; /* Borrowed until write_field returns. */
    uint32_t count;            /* U64_ARRAY length, at most 32. */
    uint32_t reserved;
} SwValue;

typedef struct SwWriteSink SwWriteSink; /* Opaque, valid only in its callback. */

typedef struct SwIpcRequest {
    uint32_t size;
    uint32_t reserved;
    SwText command;             /* Exact, registered command name. */
    SwText line;                /* Whole request object, no newline. */
    SwWriteSink *reply;
} SwIpcRequest;

typedef struct SwHostApi {
    uint32_t size;
    uint32_t abi_major;
    uint32_t abi_minor;
    uint32_t reserved;
    uint64_t capabilities;
    void *host_context;         /* Host-owned identity, valid through shutdown. */

    /* Register only during init. Host copies strings and definitions. */
    SwResult (SWMOD_CALL *register_command)(void *, const SwText *);
    SwResult (SWMOD_CALL *register_config)(void *, const SwConfigDef *);
    SwResult (SWMOD_CALL *register_status_row)(void *, const SwStatusRow *);

    /* Queries/log: any active callback, including init and shutdown.
     * get_vehicle returns NOT_FOUND if no retained native source exists.
     * Output structures are caller-owned. */
    SwResult (SWMOD_CALL *get_world_tick)(void *, SwWorldTick *);
    SwResult (SWMOD_CALL *get_vehicle)(void *, uint32_t vehicle_id, SwVehicleInfo *);
    SwResult (SWMOD_CALL *get_external_counters)(void *, SwExternalCounters *);
    SwResult (SWMOD_CALL *log)(void *, uint32_t level, const SwText *);

    /* Runtime callbacks except on_status. Registration and shutdown cannot
     * mutate world data. put_external takes ownership of the source only on OK;
     * NO_TEMPLATE, IDLE, HEAVY_NOT_ZERO and OLD are normal rejections.
     * Drops affect only the caller's sources and are idempotent. */
    SwResult (SWMOD_CALL *put_external)(void *, const SwExternalPose *);
    SwResult (SWMOD_CALL *drop_external)(void *, uint32_t vehicle_id);
    SwResult (SWMOD_CALL *drop_all_external)(void *);
    /* v1.0 host returns UNSUPPORTED for these three calls. CLEAR and
     * clear_body_pose affect only the caller's requests when supported. */
    SwResult (SWMOD_CALL *set_appearance)(void *, const SwAppearance *);
    SwResult (SWMOD_CALL *put_body_pose)(void *, const SwBodyPose *);
    SwResult (SWMOD_CALL *clear_body_pose)(void *, uint32_t vehicle_id, uint16_t body_index);

    /* Only use the sink passed to on_ipc/on_status. write_field writes a
     * scalar or u64 array to the reply/data object. The host owns ok and id
     * in IPC replies. write_row supplies text for a declared GUI row and
     * is allowed only in on_status. Duplicate keys/rows are invalid. */
    SwResult (SWMOD_CALL *write_field)(void *, SwWriteSink *, const SwText *key,
                                       const SwValue *);
    SwResult (SWMOD_CALL *write_row)(void *, SwWriteSink *, const SwText *row,
                                     const SwText *value);
} SwHostApi;

typedef struct SwModApi {
    uint32_t size;              /* In: output capacity. Out: initialized prefix. */
    uint32_t required_major;
    uint32_t required_minor;
    uint32_t reserved;
    SwText mod_id;              /* Stable lowercase ID; INI/IPC namespace. */
    SwText name;                /* Human-readable display name. */
    SwText version;             /* MOD version, separate from the ABI. */
    void *mod_context;          /* MOD-owned; released by MOD shutdown. */

    /* All callbacks optional except shutdown and on_ipc when commands exist. */
    void (SWMOD_CALL *shutdown)(void *);
    /* One entry per original recipient, in input order, only from complete
     * native ch2 msgType 18. Before relay observation and any rewrite. */
    void (SWMOD_CALL *on_game_pose)(void *, const SwGamePose *);
    /* One notification per removal record in a complete type-8 message,
     * after the host removes the corresponding relay state. May repeat. */
    void (SWMOD_CALL *on_vehicle_removed)(void *, const SwVehicleRemoved *);
    /* After discarding old world state, before the first on_tick of the new
     * generation and before processing its first frame's records. */
    void (SWMOD_CALL *on_world_reset)(void *, const SwWorldReset *);
    /* First known tick, then once when the host type-8 clock advances. */
    void (SWMOD_CALL *on_tick)(void *, const SwWorldTick *);
    /* A registered request. OK produces ok:true; INVALID may supply a text
     * error field. Other errors produce a host-defined error reply. */
    SwResult (SWMOD_CALL *on_ipc)(void *, const SwIpcRequest *);
    /* Called for a status snapshot. Publish diagnostics via the supplied sink. */
    void (SWMOD_CALL *on_status)(void *, SwWriteSink *);
    /* Initial values once in declaration order, then effective changes. */
    void (SWMOD_CALL *on_config)(void *, const SwConfigChange *);
} SwModApi;

typedef SwResult (SWMOD_CALL *SwModInit)(const SwHostApi *, SwModApi *);

/* The sole export. Host table stays valid through shutdown.
 * On OK, mod_id/name/version storage stays valid until init returns to the
 * loader and it copies the metadata, before any further MOD callback.
 * Use static or mod_context-owned storage for them. On init error the MOD
 * releases its own partially created state before returning.
 */
SWMOD_EXPORT SwResult SWMOD_CALL swmod_init(const SwHostApi *host, SwModApi *out);

#pragma pack(pop)

#ifdef __cplusplus
}
#endif

#endif /* SWMOD_H_INCLUDED */
