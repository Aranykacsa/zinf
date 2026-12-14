#include "api.h"
#include "driver.h"
#include "storage.h"
#include "helper.h"

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>

/* -----------------------------------------------------------------------
   Raw sector I/O
   ----------------------------------------------------------------------- */

int read_sector(zinf_ctx_t *ctx, uint64_t sector, uint8_t *buffer) {
    if (!ctx || !ctx->driver || !buffer) return DRIVER_ERR_PARAM;
    if (ctx->driver->read_blocks)
        return ctx->driver->read_blocks(ctx->driver, sector, buffer, 1);
    return ctx->driver->read_block(ctx->driver, sector, buffer);
}

int write_sector(zinf_ctx_t *ctx, uint64_t sector, const uint8_t *buffer) {
    if (!ctx || !ctx->driver || !buffer) return DRIVER_ERR_PARAM;
    if (ctx->driver->write_blocks)
        return ctx->driver->write_blocks(ctx->driver, sector, buffer, 1);
    return ctx->driver->write_block(ctx->driver, sector, buffer);
}

/* -----------------------------------------------------------------------
   Lifecycle
   ----------------------------------------------------------------------- */

uint8_t setup_storage(zinf_ctx_t *ctx) {
    if (!ctx || !ctx->driver || !ctx->driver->init) return STORAGE_ERR_PARAM;
    zinf_ctx_init_defaults(ctx);
    int rc = ctx->driver->init(ctx->driver);
    return (rc == DRIVER_OK) ? STORAGE_OK : STORAGE_ERR_DRIVER;
}

uint8_t zinf_format(zinf_ctx_t *ctx) {
    return log_format_v5(ctx);
}

uint8_t zinf_open(zinf_ctx_t *ctx) {
    return log_open_volume(ctx, false);
}

uint8_t zinf_open_readonly(zinf_ctx_t *ctx) {
    return log_open_volume(ctx, true);
}

uint8_t init_log_sector(zinf_ctx_t *ctx) {
    return log_init_log_sector(ctx);
}

uint8_t get_last_sector(zinf_ctx_t *ctx, uint64_t *last_sector) {
    return log_get_last_sector(ctx, last_sector);
}

/* -----------------------------------------------------------------------
   RAID read with CRC verification + mirror fallback + majority voting
   ----------------------------------------------------------------------- */

uint8_t raid_read(zinf_ctx_t *ctx, uint64_t logical_sector, uint8_t *payload) {
    return raid_read_with_header(ctx, logical_sector, payload, NULL);
}

uint8_t raid_read_with_header(zinf_ctx_t *ctx, uint64_t logical_sector, uint8_t *payload, uint8_t *header) {
    if (!ctx || !payload) return STORAGE_ERR_PARAM;

    uint8_t  raw[SECTOR_SIZE];
    uint8_t  candidates[PAYLOAD_SIZE * MAX_MIRRORS];
    uint8_t  headers[MAX_MIRRORS];
    uint8_t  valid_count  = 0;
    uint8_t  limit = (ctx->mirror_count < MAX_MIRRORS)
                     ? ctx->mirror_count : (uint8_t)MAX_MIRRORS;

    for (uint8_t m = 0; m < limit; m++) {
        uint64_t phys = logical_sector + (uint64_t)m * ctx->mirror_offset;

        if (zinf_is_bad_sector(ctx, phys)) continue;

        if (read_sector(ctx, phys, raw) != DRIVER_OK) continue;

        uint32_t stored = (uint32_t)raw[ctx->sector_size - 4]
                        | ((uint32_t)raw[ctx->sector_size - 3] << 8)
                        | ((uint32_t)raw[ctx->sector_size - 2] << 16)
                        | ((uint32_t)raw[ctx->sector_size - 1] << 24);
        uint32_t calc = zinf_crc32(raw, HEADER_SIZE + PAYLOAD_SIZE);

        if (calc == stored) {
            memcpy(&candidates[valid_count * PAYLOAD_SIZE],
                   &raw[HEADER_SIZE], PAYLOAD_SIZE);
            headers[valid_count++] = raw[0];
        }
    }

    if (valid_count == 0) return STORAGE_ERR_UNRECOVERABLE;

    if (valid_count == 1 || ctx->mirror_count < 3) {
        if (header) *header = headers[0];
        memcpy(payload, &candidates[0], PAYLOAD_SIZE);
        return STORAGE_OK;
    }

    uint8_t majority_threshold = (uint8_t)(ctx->mirror_count / 2u + 1u);
    for (uint8_t i = 0; i < valid_count; i++) {
        uint8_t votes = 1;
        for (uint8_t j = 0; j < valid_count; j++) {
            if (j != i && headers[i] == headers[j] && memcmp(&candidates[i * PAYLOAD_SIZE],
                                 &candidates[j * PAYLOAD_SIZE],
                                 PAYLOAD_SIZE) == 0) {
                votes++;
            }
        }
        if (votes >= majority_threshold) {
            if (header) *header = headers[i];
            memcpy(payload, &candidates[i * PAYLOAD_SIZE], PAYLOAD_SIZE);
            return STORAGE_OK;
        }
    }

    return STORAGE_ERR_UNRECOVERABLE;
}

/* -----------------------------------------------------------------------
   Message log
   ----------------------------------------------------------------------- */

uint8_t save_msg(zinf_ctx_t *ctx, uint8_t *msg) {
    if (!ctx || !msg) return STORAGE_ERR_PARAM;
    return log_save_msg(ctx, *msg);
}

uint8_t test_save_msg(zinf_ctx_t *ctx) {
    uint8_t msg = 5u;
    for (uint32_t i = 0; i < 1024u; i++) {
        uint8_t err = save_msg(ctx, &msg);
        if (err != STORAGE_OK) return err;
    }
    return STORAGE_OK;
}

/* -----------------------------------------------------------------------
   Synchronous typed RAID writes (zero heap allocation)
   ----------------------------------------------------------------------- */

#ifdef ZINF_TYPE_SENSOR_T_ID
#define SENSOR_WIRE_SIZE 8u  /* 2 x float32 */
#define SENSORS_PER_SECT ((PAYLOAD_SIZE - 2u) / SENSOR_WIRE_SIZE)

static inline void pack_f32_le(uint8_t out[4], float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof(u));
    out[0] = (uint8_t)(u & 0xFFu);
    out[1] = (uint8_t)((u >> 8)  & 0xFFu);
    out[2] = (uint8_t)((u >> 16) & 0xFFu);
    out[3] = (uint8_t)((u >> 24) & 0xFFu);
}

static inline void sensor_to_wire_local(uint8_t *out, const sensor_t *s) {
    pack_f32_le(&out[0], s->temp);
    pack_f32_le(&out[4], s->humidity);
}

uint8_t raid_sensor_values(zinf_ctx_t *ctx, sensor_t *buffer, size_t len) {
    if (!ctx || !buffer || len == 0u) return STORAGE_ERR_PARAM;

    uint64_t last_log_index = 0u;
    uint8_t  rc = log_get_last_sector(ctx, &last_log_index);
    if (rc != STORAGE_OK) return rc;

    size_t num_chunks = 1u + (len - 1u) / SENSORS_PER_SECT;
    if (last_log_index == UINT64_MAX) return STORAGE_ERR_FULL;
    uint64_t base_cursor = last_log_index + 1u;

    rc = zinf_storage_bounds_check(ctx, base_cursor, num_chunks);
    if (rc != STORAGE_OK) return rc;

    uint8_t degraded = 0u;
    uint8_t sector[SECTOR_SIZE];
    for (size_t i = 0; i < num_chunks; i++) {
        size_t start_rec = i * SENSORS_PER_SECT;
        size_t count     = (len - start_rec < SENSORS_PER_SECT)
                           ? (len - start_rec) : SENSORS_PER_SECT;

        memset(sector, 0, sizeof(sector));
        sector[0] = ZINF_HDR_COUNTED_SENSOR;
        for (size_t j = 0; j < count; j++) {
            sensor_to_wire_local(sector + HEADER_SIZE + j * SENSOR_WIRE_SIZE,
                                 &buffer[start_rec + j]);
        }
        sector[SECTOR_SIZE - 6] = (uint8_t)(count & 0xFFu);
        sector[SECTOR_SIZE - 5] = (uint8_t)((count >> 8) & 0xFFu);

        uint32_t crc = zinf_crc32(sector, HEADER_SIZE + PAYLOAD_SIZE);
        sector[SECTOR_SIZE - 4] = (uint8_t)(crc & 0xFFu);
        sector[SECTOR_SIZE - 3] = (uint8_t)((crc >> 8) & 0xFFu);
        sector[SECTOR_SIZE - 2] = (uint8_t)((crc >> 16) & 0xFFu);
        sector[SECTOR_SIZE - 1] = (uint8_t)((crc >> 24) & 0xFFu);

        uint8_t written = 0u;
        for (uint8_t m = 0; m < ctx->mirror_count; m++) {
            uint8_t mrc = zinf_storage_write_mirror(ctx, base_cursor + i, m, sector, &written, &degraded);
            if (mrc != STORAGE_OK) return mrc;
        }
        if (!written) return STORAGE_ERR_DRIVER;
    }

    /* Barrier 1: persist all data mirrors before publishing the checkpoint */
    rc = zinf_storage_sync(ctx);
    if (rc != STORAGE_OK) return rc;

    uint64_t new_last = base_cursor + (uint64_t)num_chunks - 1u;
    rc = zinf_storage_commit_checkpoint(ctx, new_last, ctx->next_seq + (uint64_t)len);
    if (rc != STORAGE_OK) return rc;

    return degraded ? STORAGE_WARN_DEGRADED : STORAGE_OK;
}
#endif /* ZINF_TYPE_SENSOR_T_ID */

uint8_t zinf_write_record(zinf_ctx_t *ctx, uint8_t type_id,
                          const void *wire_data, uint16_t wire_len,
                          const zinf_timestamp_t *ts) {
    if (!ctx || type_id == 0u || !wire_data || wire_len == 0u) return STORAGE_ERR_PARAM;

    uint8_t  tb  = ts ? ts->time_base : (uint8_t)ZINF_TIME_NONE;
    uint64_t tv  = ts ? ts->value : 0u;
    if (tb > ZINF_TIME_BOOT_US) return STORAGE_ERR_PARAM;

    uint64_t last_log_index = 0u;
    uint8_t  rc = log_get_last_sector(ctx, &last_log_index);
    if (rc != STORAGE_OK) return rc;
    if (ctx->format_version != META_FORMAT_VER) return STORAGE_ERR_UNSUPPORTED_VERSION;

    if (last_log_index == UINT64_MAX) return STORAGE_ERR_FULL;
    uint64_t target = last_log_index + 1u;

    rc = zinf_storage_bounds_check(ctx, target, 1u);
    if (rc != STORAGE_OK) return rc;

    if (ctx->boot_session == 0u) ctx->boot_session = 1u;

    uint8_t sector[SECTOR_SIZE];
    zinf_typed_sector_begin(sector, ctx->boot_session, ctx->next_seq);
    if (!zinf_typed_sector_append(sector, type_id, wire_data, wire_len, tb, tv))
        return STORAGE_ERR_PARAM;
    zinf_typed_sector_finish(sector);

    uint8_t written  = 0u;
    uint8_t degraded = 0u;
    for (uint8_t m = 0; m < ctx->mirror_count; m++) {
        uint8_t mrc = zinf_storage_write_mirror(ctx, target, m, sector, &written, &degraded);
        if (mrc != STORAGE_OK) return mrc;
    }
    if (!written) return STORAGE_ERR_DRIVER;

    rc = zinf_storage_sync(ctx);
    if (rc != STORAGE_OK) return rc;

    rc = zinf_storage_commit_checkpoint(ctx, target, ctx->next_seq + 1u);
    if (rc != STORAGE_OK) return rc;

    return degraded ? STORAGE_WARN_DEGRADED : STORAGE_OK;
}

/* -----------------------------------------------------------------------
   Fault detection and recovery
   ----------------------------------------------------------------------- */

uint8_t zinf_check_sector(zinf_ctx_t *ctx, uint64_t logical_sector,
                           zinf_sector_health_t *out) {
    if (!ctx || !out) return STORAGE_ERR_PARAM;

    uint8_t raw[SECTOR_SIZE];
    uint8_t limit = (ctx->mirror_count < MAX_MIRRORS)
                    ? ctx->mirror_count : (uint8_t)MAX_MIRRORS;

    out->valid_count = 0u;
    for (uint8_t m = 0; m < MAX_MIRRORS; m++)
        out->status[m] = ZINF_MIRROR_IO_ERR;

    for (uint8_t m = 0; m < limit; m++) {
        uint64_t phys = logical_sector + (uint64_t)m * ctx->mirror_offset;

        if (zinf_is_bad_sector(ctx, phys)) {
            out->status[m] = ZINF_MIRROR_BLACKLIST;
            continue;
        }

        if (read_sector(ctx, phys, raw) != DRIVER_OK) {
            out->status[m] = ZINF_MIRROR_IO_ERR;
            continue;
        }

        uint32_t stored = (uint32_t)raw[ctx->sector_size - 4]
                        | ((uint32_t)raw[ctx->sector_size - 3] << 8)
                        | ((uint32_t)raw[ctx->sector_size - 2] << 16)
                        | ((uint32_t)raw[ctx->sector_size - 1] << 24);
        uint32_t calc = zinf_crc32(raw, HEADER_SIZE + PAYLOAD_SIZE);

        if (calc == stored) {
            out->status[m] = ZINF_MIRROR_OK;
            out->valid_count++;
        } else {
            out->status[m] = ZINF_MIRROR_CRC_FAIL;
        }
    }

    return STORAGE_OK;
}

static uint8_t recover_from_health(zinf_ctx_t *ctx, uint64_t logical_sector,
                                   const zinf_sector_health_t *health) {
    uint8_t limit = (ctx->mirror_count < MAX_MIRRORS)
                    ? ctx->mirror_count : (uint8_t)MAX_MIRRORS;
    int8_t  good_mirror = -1;

    for (uint8_t m = 0; m < limit; m++) {
        if (health->status[m] == ZINF_MIRROR_OK) {
            good_mirror = (int8_t)m;
            break;
        }
    }

    if (good_mirror < 0) {
        for (uint8_t m = 0; m < limit; m++) {
            if (health->status[m] != ZINF_MIRROR_BLACKLIST)
                zinf_mark_bad_sector(ctx, logical_sector + (uint64_t)m * ctx->mirror_offset);
        }
        return STORAGE_ERR_UNRECOVERABLE;
    }

    uint8_t  good_buf[SECTOR_SIZE];
    uint64_t good_phys = logical_sector + (uint64_t)good_mirror * ctx->mirror_offset;
    if (read_sector(ctx, good_phys, good_buf) != DRIVER_OK)
        return STORAGE_ERR_DRIVER;

    uint8_t result = STORAGE_OK;
    uint8_t verify_buf[SECTOR_SIZE];
    for (uint8_t m = 0; m < limit; m++) {
        if (health->status[m] == ZINF_MIRROR_OK)        continue;
        if (health->status[m] == ZINF_MIRROR_BLACKLIST)  continue;

        uint64_t phys = logical_sector + (uint64_t)m * ctx->mirror_offset;

        if (write_sector(ctx, phys, good_buf) != DRIVER_OK) {
            zinf_mark_bad_sector(ctx, phys);
            result = STORAGE_WARN_DEGRADED;
            continue;
        }

        if (read_sector(ctx, phys, verify_buf) != DRIVER_OK) {
            zinf_mark_bad_sector(ctx, phys);
            result = STORAGE_WARN_DEGRADED;
            continue;
        }
        uint32_t stored = (uint32_t)verify_buf[ctx->sector_size - 4]
                        | ((uint32_t)verify_buf[ctx->sector_size - 3] << 8)
                        | ((uint32_t)verify_buf[ctx->sector_size - 2] << 16)
                        | ((uint32_t)verify_buf[ctx->sector_size - 1] << 24);
        uint32_t calc = zinf_crc32(verify_buf, HEADER_SIZE + PAYLOAD_SIZE);
        if (calc != stored || memcmp(verify_buf, good_buf, sizeof(good_buf)) != 0) {
            zinf_mark_bad_sector(ctx, phys);
            result = STORAGE_WARN_DEGRADED;
        }
    }

    return result;
}

uint8_t zinf_recover_sector(zinf_ctx_t *ctx, uint64_t logical_sector) {
    zinf_sector_health_t health;
    uint8_t rc = zinf_check_sector(ctx, logical_sector, &health);
    if (rc != STORAGE_OK) return rc;
    return recover_from_health(ctx, logical_sector, &health);
}

uint8_t zinf_scrub(zinf_ctx_t *ctx, uint64_t start, uint64_t end,
                   zinf_scrub_report_t *report) {
    if (!ctx) return STORAGE_ERR_PARAM;

    if (report) {
        report->repair_failed = 0u;
        report->checked       = 0u;
        report->healthy       = 0u;
        report->repaired      = 0u;
        report->unrecoverable = 0u;
    }

    for (uint64_t logical = start; logical <= end; logical++) {
        zinf_sector_health_t health;
        zinf_check_sector(ctx, logical, &health);

        if (report) report->checked++;

        uint8_t limit = (ctx->mirror_count < MAX_MIRRORS)
                        ? ctx->mirror_count : (uint8_t)MAX_MIRRORS;

        uint8_t ok_before = health.valid_count;
        uint8_t active = 0u;
        for (uint8_t m = 0; m < limit; m++)
            if (health.status[m] != ZINF_MIRROR_BLACKLIST) active++;

        if (ok_before == active && active > 0u) {
            if (report) report->healthy++;
            continue;
        }

        uint8_t rc = recover_from_health(ctx, logical, &health);
        if (report) {
            if (rc == STORAGE_ERR_UNRECOVERABLE)
                report->unrecoverable++;
            else if (rc != STORAGE_OK)
                report->repair_failed++;
            else
                report->repaired++;
        }
    }

    return STORAGE_OK;
}
