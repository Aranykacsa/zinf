#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* =========================
   Sector geometry
   ========================= */
#ifndef SECTOR_SIZE
#define SECTOR_SIZE 512u
#endif

#ifndef HEADER_SIZE
#define HEADER_SIZE 1u
#endif

/* CRC is stored in last 4 bytes of sector */
#ifndef PAYLOAD_SIZE
#define PAYLOAD_SIZE (SECTOR_SIZE - HEADER_SIZE - 4u)
#endif

/* Default mirror count (used as fallback; overridden at runtime via zinf_ctx) */
#ifndef RAID_MIRRORS
#define RAID_MIRRORS 3u
#endif

/* Default reserved metadata sectors (from zinf.yaml) */
#ifndef ZINF_METADATA_SECTORS
#define ZINF_METADATA_SECTORS 4u
#endif

/* Maximum supported mirror count — raid_read() candidates[] is sized for this */
#define MAX_MIRRORS 5u

/* Bad-sector blacklist capacity in zinf_ctx_t (from zinf.yaml max_bad_sectors) */
#define MAX_BAD_SECTORS 64u

/* =========================
   Metadata sector layout
   ---------------------------------
   Format v5 uses two alternating physical checkpoint sectors at
   log_sector+0 (Slot A) and log_sector+1 (Slot B), each CRC32-protected:
     [0..3]    Magic bytes: 'Z' 'I' 'N' 'F'  (0x5A 0x49 0x4E 0x46)
     [4..5]    Format version: 5 (uint16 LE)
     [6..7]    Flags (uint16 LE; bit 0 = inline msg, bit 1 = ring mode, bit 2 = ring wrapped)
     [8..15]   generation       (uint64 LE, monotonic, >= 1)
     [16..23]  last_sector      (uint64 LE, last committed logical LBA)
     [24..27]  boot_session     (uint32 LE, incremented on write session)
     [28..31]  sector_size      (uint32 LE)
     [32..39]  mirror_offset    (uint64 LE)
     [40..47]  next_seq         (uint64 LE, next global record sequence)
     [48]      mirror_count     (uint8)
     [49]      metadata_sectors (uint8, >= 2)
     [50..51]  msg_write_pos    (uint16 LE)
     [52..55]  ring_wraps       (uint32 LE, 0 in linear mode)
     [56..63]  tail_sector      (uint64 LE, oldest valid logical LBA when wrapped, else 0)
     [64..S-5] inline message log (when metadata_sectors == 2)
     [S-4..S-1] CRC32 over [0..S-5] (uint32 LE)
   When metadata_sectors > 2, sectors [log_sector+2 .. log_sector+metadata_sectors-1]
   store the dedicated message log.
   Legacy Format v4 constants are retained for backwards-compatible reading.
   ========================= */
#define META_MAGIC_B0             0x5Au  /* 'Z' */
#define META_MAGIC_B1             0x49u  /* 'I' */
#define META_MAGIC_B2             0x4Eu  /* 'N' */
#define META_MAGIC_B3             0x46u  /* 'F' */
#define META_FORMAT_VER_V4        4u
#define META_FORMAT_VER           5u
#define META_MAGIC_SIZE           8u     /* 4 magic + 2 version + 2 reserved/flags */

/* Format v5 checkpoint field offsets */
#define ZINF_CKPT_SLOTS            2u
#define ZINF_CKPT_HDR_SIZE         64u
#define ZINF_CKPT_INLINE_MSG_CAP   (SECTOR_SIZE - ZINF_CKPT_HDR_SIZE - 4u)
#define ZINF_CKPT_FLAG_MSG_INLINE  0x0001u
#define ZINF_CKPT_FLAG_RING_MODE   0x0002u
#define ZINF_CKPT_FLAG_RING_WRAPPED 0x0004u
#define ZINF_FMT_LINEAR            0x0000u
#define ZINF_FMT_RING              ZINF_CKPT_FLAG_RING_MODE
#define ZINF_CKPT_OFF_MAGIC        0u
#define ZINF_CKPT_OFF_VERSION      4u
#define ZINF_CKPT_OFF_FLAGS        6u
#define ZINF_CKPT_OFF_GENERATION   8u
#define ZINF_CKPT_OFF_LAST_SECT    16u
#define ZINF_CKPT_OFF_BOOT_SESS    24u
#define ZINF_CKPT_OFF_SECTOR_SZ    28u
#define ZINF_CKPT_OFF_MIRROR_OFF   32u
#define ZINF_CKPT_OFF_NEXT_SEQ     40u
#define ZINF_CKPT_OFF_MIRROR_CNT   48u
#define ZINF_CKPT_OFF_META_SECTS   49u
#define ZINF_CKPT_OFF_MSG_POS      50u
#define ZINF_CKPT_OFF_RING_WRAPS   52u
#define ZINF_CKPT_OFF_TAIL_SECT    56u
#define ZINF_CKPT_OFF_MSG_INLINE   64u

/* Data sector header bytes */
#define ZINF_HDR_LEGACY_SENSOR    0x01u
#define ZINF_HDR_COUNTED_SENSOR   0x81u
#define ZINF_HDR_TYPED_RECORDS    0x82u

/* Typed framed record stream sector (0x82) constants */
#define ZINF_TYPED_SECT_HDR_SIZE  16u
#define ZINF_TYPED_REC_HDR_SIZE   4u
#define ZINF_TYPED_TS_SIZE        8u
#define ZINF_TYPED_MAX_WIRE_SIZE  (PAYLOAD_SIZE - ZINF_TYPED_SECT_HDR_SIZE - ZINF_TYPED_REC_HDR_SIZE - ZINF_TYPED_TS_SIZE)

/* Optional sample timestamp time bases (stored in record flags bits [2:0]) */
#define ZINF_TIME_NONE            0u  /* No timestamp present (0 bytes) */
#define ZINF_TIME_UTC_MS          1u  /* UTC milliseconds since Unix epoch (uint64 LE) */
#define ZINF_TIME_BOOT_MS         2u  /* Elapsed milliseconds since boot (uint64 LE) */
#define ZINF_TIME_UTC_US          3u  /* UTC microseconds since Unix epoch (uint64 LE) */
#define ZINF_TIME_BOOT_US         4u  /* Elapsed microseconds since boot (uint64 LE) */
#define ZINF_TIME_MASK            0x07u

/* Legacy Format v4 header offsets & message log constants */
#define META_COPY_SLOT_BASE       META_MAGIC_SIZE                            /* = 8  */
#define META_COPY_STRIDE          10u                                        /* bytes per copy slot */
#define META_COPIES               3u                                        /* redundant copies    */
#define META_WRITE_POS_OFF        (META_COPY_SLOT_BASE + META_COPIES * META_COPY_STRIDE) /* = 38 */
#define META_FLAGS_OFF            (META_WRITE_POS_OFF + 2u)                              /* = 40 */
#define META_HDR_SIZE             (META_FLAGS_OFF + 1u)                                  /* = 41 */

/* Legacy v4 message log capacity */
#define MSG_LOG_CAP_S0            (SECTOR_SIZE - META_HDR_SIZE)           /* 471 bytes  */
#define MSG_LOG_CAP_S1            SECTOR_SIZE                              /* 512 bytes  */
#define MSG_LOG_TOTAL_CAP         (MSG_LOG_CAP_S0 + MSG_LOG_CAP_S1)       /* 983 bytes  */

/* =========================
   Storage return codes
   ========================= */
#define STORAGE_OK                 0u
#define STORAGE_ERR_PARAM          1u
#define STORAGE_ERR_DRIVER         2u
#define STORAGE_ERR_LOG_FULL       3u
#define STORAGE_ERR_UNRECOVERABLE  4u
/* Non-fatal: write committed to >=1 mirror but fewer than mirror_count */
#define STORAGE_WARN_DEGRADED      5u
/* Fatal: write would exceed device capacity or cross the mirror boundary */
#define STORAGE_ERR_FULL           6u
/* Volume does not contain a recognizable ZINF header */
#define STORAGE_ERR_INVALID_FORMAT 7u
/* Recognizable ZINF volume but checkpoints/metadata are damaged */
#define STORAGE_ERR_CORRUPT        8u
/* Async workspace queue is full; caller retains ownership of data */
#define STORAGE_ERR_QUEUE_FULL     9u
/* Async logger has been closed */
#define STORAGE_ERR_CLOSED        10u
/* Storage context has not been opened or formatted */
#define STORAGE_ERR_NOT_OPEN      11u
/* Recognizable ZINF header with unsupported/legacy version for embedded open */
#define STORAGE_ERR_UNSUPPORTED_VERSION 12u
/* Embedded reader reached end of committed records */
#define STORAGE_ERR_EOF           13u

/* Driver return codes */
#define DRIVER_OK        0
#define DRIVER_ERR_IO    1
#define DRIVER_ERR_INIT  2
#define DRIVER_ERR_PARAM 3

/* =========================
   Data types
   ========================= */
#define ZINF_TYPE_SENSOR_T_ID        1u
#define ZINF_TYPE_SENSOR_T_WIRE_SIZE 8u
typedef struct sensor_t {
    float temp;
    float humidity;
} sensor_t;
size_t sensor_t_to_wire(uint8_t *out, const sensor_t *s);
bool   sensor_t_from_wire(const uint8_t *in, size_t in_len, sensor_t *out);

/* =========================
   Runtime context
   ========================= */
struct driver_t;

typedef struct zinf_ctx_t {
    struct driver_t *driver;
    uint32_t         sector_size;      /* bytes per sector (default SECTOR_SIZE) */
    uint8_t          mirror_count;     /* number of RAID mirrors                 */
    uint8_t          metadata_sectors; /* sectors reserved for metadata          */
    uint64_t         mirror_offset;    /* sectors between mirror copies          */
    uint64_t         log_sector;       /* LBA of metadata sector (default 0)     */
    uint64_t         raid_offset;      /* runtime-computed mirror spacing        */
    /* bad-sector blacklist — RAM only; rebuilt via zinf_scrub() at startup */
    uint64_t         bad_sectors[MAX_BAD_SECTORS];
    uint8_t          bad_sector_count;
    /* Format v5 runtime checkpoint state */
    uint16_t         format_version;   /* 5 for v5, 4 for legacy v4, 0 = unset   */
    uint8_t          active_ckpt_slot; /* 0 or 1 for v5 alternating checkpoints  */
    uint8_t          is_open;          /* 1 after zinf_open or zinf_format       */
    uint64_t         generation;       /* monotonic v5 checkpoint generation     */
    uint64_t         last_sector;      /* cached last committed logical sector   */
    uint64_t         next_seq;         /* next global record sequence number     */
    uint32_t         boot_session;     /* current write boot session ID          */
    uint16_t         msg_write_pos;    /* cached message log write position      */
    uint16_t         ckpt_flags;       /* active Format v5 checkpoint flags      */
    uint32_t         ring_wraps;       /* circular overwrite wrap counter        */
    uint64_t         tail_sector;      /* oldest valid LBA when ring wrapped     */
} zinf_ctx_t;

/* Default global instance (set by platform file) */
extern zinf_ctx_t *zinf_ctx;

/* Initialise *ctx from compile-time defaults.
   Caller must set ctx->driver before calling this. */
void zinf_ctx_init_defaults(zinf_ctx_t *ctx);

/* Runtime message log capacity for the active format and metadata_sectors */
static inline uint16_t zinf_msg_log_capacity(const zinf_ctx_t *ctx) {
    if (!ctx) return 0u;
    if (ctx->format_version == META_FORMAT_VER_V4) return (uint16_t)MSG_LOG_TOTAL_CAP;
    if (ctx->metadata_sectors <= 2u) return (uint16_t)ZINF_CKPT_INLINE_MSG_CAP;
    uint32_t cap = (uint32_t)(ctx->metadata_sectors - 2u) * ctx->sector_size;
    return (cap > 65535u) ? 65535u : (uint16_t)cap;
}

/* =========================
   Bad-sector blacklist helpers (static inline — available everywhere config.h is included)
   ========================= */
static inline bool zinf_is_bad_sector(const zinf_ctx_t *ctx, uint64_t lba) {
    for (uint8_t _i = 0; _i < ctx->bad_sector_count; _i++)
        if (ctx->bad_sectors[_i] == lba) return true;
    return false;
}

static inline uint8_t zinf_mark_bad_sector(zinf_ctx_t *ctx, uint64_t lba) {
    if (zinf_is_bad_sector(ctx, lba))             return STORAGE_OK;
    if (ctx->bad_sector_count >= MAX_BAD_SECTORS) return STORAGE_ERR_PARAM;
    ctx->bad_sectors[ctx->bad_sector_count++] = lba;
    return STORAGE_OK;
}

static inline void zinf_clear_bad_sectors(zinf_ctx_t *ctx) {
    ctx->bad_sector_count = 0u;
}
