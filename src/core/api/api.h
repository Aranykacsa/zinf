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

/* Explicit format vs non-destructive open:
 * - zinf_format(): explicitly formats the medium as ZINF Format v5 (writes
 *   initial alternating checkpoint slot 0 and zeros metadata area).
 * - zinf_open(): non-destructively opens an existing Format v5 volume. Never
 *   writes to media. Returns STORAGE_ERR_INVALID_FORMAT on non-ZINF media,
 *   STORAGE_ERR_CORRUPT if both v5 checkpoints are damaged, or
 *   STORAGE_ERR_UNSUPPORTED_VERSION on legacy v4 or unknown format versions.
 * - zinf_open_readonly(): non-destructively opens Format v5 or legacy Format v4
 *   volumes for host tools and Studio export. Never writes to media.
 */
uint8_t zinf_format(zinf_ctx_t *ctx);
uint8_t zinf_open(zinf_ctx_t *ctx);
uint8_t zinf_open_readonly(zinf_ctx_t *ctx);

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
