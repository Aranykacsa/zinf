#pragma once
#include <stdint.h>
#include <stddef.h>
#include "config.h"

/* Optional timestamp attached to a typed measurement record */
typedef struct {
    uint8_t  time_base; /* ZINF_TIME_NONE / UTC_MS / BOOT_MS / UTC_US / BOOT_US */
    uint64_t value;     /* ms or us value (ignored when time_base == ZINF_TIME_NONE) */
} zinf_timestamp_t;

/* Storage lifecycle */
uint8_t setup_storage(zinf_ctx_t *ctx);
uint8_t init_log_sector(zinf_ctx_t *ctx);

/* Explicit format vs non-destructive open & lifecycle:
 * - zinf_format(): explicitly formats the medium as linear Format v5 (writes
 *   initial alternating checkpoint slot 0 and zeros metadata area).
 * - zinf_format_ring(): formats as circular/ring Format v5 (retire-before-
 *   overwrite crash-safe wraparound).
 * - zinf_format_ex(): formats with explicit flags (ZINF_FMT_LINEAR or ZINF_FMT_RING).
 * - zinf_open(): non-destructively opens an existing Format v5 volume. Never
 *   writes to media. Returns STORAGE_ERR_INVALID_FORMAT on non-ZINF media,
 *   STORAGE_ERR_CORRUPT if both v5 checkpoints are damaged, or
 *   STORAGE_ERR_UNSUPPORTED_VERSION on legacy v4 or unknown format versions.
 * - zinf_open_readonly(): non-destructively opens Format v5 or legacy Format v4
 *   volumes for host tools and Studio export. Never writes to media.
 * - zinf_close_ctx(): syncs and deinitializes the underlying storage driver so
 *   removable media can be swapped cleanly.
 * - zinf_remount(): closes (if open), re-initializes the driver, and opens the
 *   newly inserted volume (optionally formatting blank non-ZINF media).
 */
uint8_t zinf_format(zinf_ctx_t *ctx);
uint8_t zinf_format_ring(zinf_ctx_t *ctx);
uint8_t zinf_format_ex(zinf_ctx_t *ctx, uint16_t format_flags);
uint8_t zinf_open(zinf_ctx_t *ctx);
uint8_t zinf_open_readonly(zinf_ctx_t *ctx);
uint8_t zinf_close_ctx(zinf_ctx_t *ctx);
uint8_t zinf_remount(zinf_ctx_t *ctx, bool auto_format_if_blank, uint16_t format_flags);

/* Raw sector I/O (bypass RAID) */
int read_sector(zinf_ctx_t *ctx, uint64_t sector, uint8_t *buffer);
int write_sector(zinf_ctx_t *ctx, uint64_t sector, const uint8_t *buffer);

/* RAID read: verifies CRC, falls back through mirrors, majority votes when M>=3 */
uint8_t raid_read(zinf_ctx_t *ctx, uint64_t logical_sector, uint8_t *payload);
uint8_t raid_read_with_header(zinf_ctx_t *ctx, uint64_t logical_sector, uint8_t *payload, uint8_t *header);

/* Message log */
uint8_t save_msg(zinf_ctx_t *ctx, uint8_t *msg);
uint8_t test_save_msg(zinf_ctx_t *ctx);

/* Synchronous typed RAID writes */
#ifdef ZINF_TYPE_SENSOR_T_ID
uint8_t raid_sensor_values(zinf_ctx_t *ctx, sensor_t *buffer, size_t len);
#endif
uint8_t zinf_write_record(zinf_ctx_t *ctx, uint8_t type_id,
                          const void *wire_data, uint16_t wire_len,
                          const zinf_timestamp_t *ts);
uint8_t get_last_sector(zinf_ctx_t *ctx, uint64_t *last_sector);

/* -----------------------------------------------------------------------
   Fault detection and recovery
   ----------------------------------------------------------------------- */

/* Per-mirror status codes used in zinf_sector_health_t */
#define ZINF_MIRROR_OK        0u  /* CRC verified                          */
#define ZINF_MIRROR_IO_ERR    1u  /* read_sector failed                    */
#define ZINF_MIRROR_CRC_FAIL  2u  /* CRC mismatch                          */
#define ZINF_MIRROR_BLACKLIST 3u  /* LBA is in bad-sector list — skipped   */

/* Per-sector health snapshot returned by zinf_check_sector() */
typedef struct {
    uint8_t status[MAX_MIRRORS]; /* per-mirror status (ZINF_MIRROR_*)     */
    uint8_t valid_count;         /* mirrors with status == ZINF_MIRROR_OK */
} zinf_sector_health_t;

/* Scrub statistics returned by zinf_scrub() */
typedef struct {
    uint32_t checked;       /* logical sectors examined                   */
    uint32_t healthy;       /* all mirrors OK, no repair needed           */
    uint32_t repaired;      /* all attempted mirror repairs verified       */
    uint32_t unrecoverable; /* no valid mirror found                      */
    uint32_t repair_failed; /* source read or mirror repair failed        */
} zinf_scrub_report_t;

uint8_t zinf_check_sector(zinf_ctx_t *ctx, uint64_t logical_sector,
                           zinf_sector_health_t *out);
uint8_t zinf_recover_sector(zinf_ctx_t *ctx, uint64_t logical_sector);
uint8_t zinf_scrub(zinf_ctx_t *ctx, uint64_t start, uint64_t end,
                   zinf_scrub_report_t *report);
/* Scrub all currently committed logical sectors (handles both linear and wrapped ring volumes). */
uint8_t zinf_scrub_volume(zinf_ctx_t *ctx, zinf_scrub_report_t *report);

/* -----------------------------------------------------------------------
   Embedded readback / telemetry offload cursor (zero dynamic allocation)
   ----------------------------------------------------------------------- */

/* Read-only view of one decoded committed record.
 * `wire` points into the caller's zinf_reader_t internal sector buffer and
 * remains valid until the next zinf_reader_next() / zinf_reader_seek_seq() call. */
typedef struct {
    uint64_t       seq;          /* Log-wide monotonic sequence number */
    uint64_t       sector;       /* Logical sector containing this record */
    uint32_t       boot_session; /* Boot session ID (0 for legacy 0x81/0x01) */
    uint16_t       record_index; /* 0-based index within the sector */
    uint8_t        type_id;      /* Schema data_types[].id */
    uint8_t        time_base;    /* ZINF_TIME_* */
    uint64_t       timestamp;    /* Raw ms/us timestamp (0 when ZINF_TIME_NONE) */
    uint16_t       wire_len;     /* Wire payload length in bytes */
    const uint8_t *wire;         /* Little-endian packed struct bytes */
} zinf_record_view_t;

/* Caller-allocated zero-heap committed log iterator.
 * Iterates records in chronological order across both linear and circular
 * (wrapped) Format v5 volumes as well as legacy counted/v4 sectors. */
typedef struct {
    zinf_ctx_t *ctx;
    uint64_t    cur_sector;
    uint64_t    loaded_sector;
    uint64_t    sectors_remaining;
    uint64_t    skipped_sectors;
    uint64_t    next_seq_hint;
    uint32_t    cur_boot_session;
    uint16_t    cur_rec_idx;
    uint16_t    cur_rec_count;
    uint16_t    cur_byte_off;
    uint16_t    cur_used_bytes;
    uint8_t     cur_hdr;
    uint8_t     sector_loaded;
    uint8_t     sector_buf[PAYLOAD_SIZE];
} zinf_reader_t;

/* Initialize *r at the oldest committed sector of an opened volume. */
uint8_t zinf_reader_init(zinf_reader_t *r, zinf_ctx_t *ctx);

/* Position *r at the first committed record whose sequence number is >= min_seq.
 * Returns STORAGE_OK if positioned (or STORAGE_ERR_EOF if all committed records
 * have seq < min_seq). Useful for resuming BLE/LoRa/UART telemetry offload. */
uint8_t zinf_reader_seek_seq(zinf_reader_t *r, uint64_t min_seq);

/* Read the next committed record in chronological order.
 * Unreadable sectors are skipped and counted in r->skipped_sectors.
 * Returns STORAGE_OK (fills *out), STORAGE_ERR_EOF, or STORAGE_ERR_PARAM. */
uint8_t zinf_reader_next(zinf_reader_t *r, zinf_record_view_t *out);
