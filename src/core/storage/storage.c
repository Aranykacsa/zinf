#include "storage.h"
#include "driver.h"
#include "config.h"
#include "helper.h"

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <string.h>

/* -----------------------------------------------------------------------
   Little-endian serialization helpers
   ----------------------------------------------------------------------- */

static inline uint16_t rd_u16_le(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t rd_u32_le(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static inline uint64_t rd_u64_le(const uint8_t *p) {
    return (uint64_t)p[0]
         | ((uint64_t)p[1] << 8)
         | ((uint64_t)p[2] << 16)
         | ((uint64_t)p[3] << 24)
         | ((uint64_t)p[4] << 32)
         | ((uint64_t)p[5] << 40)
         | ((uint64_t)p[6] << 48)
         | ((uint64_t)p[7] << 56);
}

static inline void wr_u16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static inline void wr_u32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline void wr_u64_le(uint8_t *p, uint64_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
    p[4] = (uint8_t)((v >> 32) & 0xFFu);
    p[5] = (uint8_t)((v >> 40) & 0xFFu);
    p[6] = (uint8_t)((v >> 48) & 0xFFu);
    p[7] = (uint8_t)((v >> 56) & 0xFFu);
}

/* -----------------------------------------------------------------------
   Driver I/O helpers
   ----------------------------------------------------------------------- */

static int ctx_read_sector(zinf_ctx_t *ctx, uint64_t lba, uint8_t *buf) {
    if (!ctx || !ctx->driver) return DRIVER_ERR_PARAM;
    if (ctx->driver->read_blocks)
        return ctx->driver->read_blocks(ctx->driver, lba, buf, 1);
    return ctx->driver->read_block(ctx->driver, lba, buf);
}

static int ctx_write_sector(zinf_ctx_t *ctx, uint64_t lba, const uint8_t *buf) {
    if (!ctx || !ctx->driver) return DRIVER_ERR_PARAM;
    if (ctx->driver->write_blocks)
        return ctx->driver->write_blocks(ctx->driver, lba, buf, 1);
    return ctx->driver->write_block(ctx->driver, lba, buf);
}

uint8_t zinf_storage_sync(zinf_ctx_t *ctx) {
    if (!ctx || !ctx->driver) return STORAGE_ERR_PARAM;
    if (ctx->driver->sync) {
        if (ctx->driver->sync(ctx->driver) != DRIVER_OK)
            return STORAGE_ERR_DRIVER;
    }
    return STORAGE_OK;
}

static bool has_zinf_magic(const uint8_t *buf) {
    return buf[0] == META_MAGIC_B0
        && buf[1] == META_MAGIC_B1
        && buf[2] == META_MAGIC_B2
        && buf[3] == META_MAGIC_B3;
}

/* -----------------------------------------------------------------------
   Format v5 checkpoint parsing & validation
   ----------------------------------------------------------------------- */

typedef struct {
    uint16_t flags;
    uint64_t generation;
    uint64_t last_sector;
    uint32_t boot_session;
    uint32_t sector_size;
    uint64_t mirror_offset;
    uint64_t next_seq;
    uint8_t  mirror_count;
    uint8_t  metadata_sectors;
    uint16_t msg_write_pos;
} zinf_ckpt_t;

static bool cursor_in_range(const zinf_ctx_t *ctx, uint64_t last_sector,
                            uint8_t meta_sects, uint8_t mirror_count,
                            uint64_t mirror_offset) {
    if (meta_sects < 2u || mirror_count == 0u || mirror_count > MAX_MIRRORS)
        return false;
    if (last_sector < (uint64_t)(meta_sects - 1u))
        return false;

    uint64_t total = (ctx->driver) ? ctx->driver->total_sectors : 0u;
    if (total > 0u && (uint64_t)meta_sects > total)
        return false;

    if (mirror_count > 1u) {
        if (mirror_offset == 0u) return false;
        if (last_sector >= (uint64_t)meta_sects) {
            if (last_sector - (uint64_t)meta_sects >= mirror_offset)
                return false;
        }
    }

    if (total > 0u && last_sector >= (uint64_t)meta_sects) {
        uint64_t last_mirror = (uint64_t)(mirror_count - 1u);
        if (last_mirror > 0u && mirror_offset > UINT64_MAX / last_mirror)
            return false;
        uint64_t mirror_span = last_mirror * mirror_offset;
        if (last_sector > UINT64_MAX - mirror_span)
            return false;
        if (last_sector + mirror_span >= total)
            return false;
    }

    return true;
}

static bool v5_parse_checkpoint(const zinf_ctx_t *ctx, const uint8_t *buf, zinf_ckpt_t *out) {
    if (!has_zinf_magic(buf)) return false;
    if (rd_u16_le(buf + ZINF_CKPT_OFF_VERSION) != META_FORMAT_VER) return false;

    uint32_t stored_crc = rd_u32_le(buf + SECTOR_SIZE - 4u);
    uint32_t calc_crc   = zinf_crc32(buf, SECTOR_SIZE - 4u);
    if (stored_crc != calc_crc) return false;

    zinf_ckpt_t ck;
    ck.flags            = rd_u16_le(buf + ZINF_CKPT_OFF_FLAGS);
    ck.generation       = rd_u64_le(buf + ZINF_CKPT_OFF_GENERATION);
    ck.last_sector      = rd_u64_le(buf + ZINF_CKPT_OFF_LAST_SECT);
    ck.boot_session     = rd_u32_le(buf + ZINF_CKPT_OFF_BOOT_SESS);
    ck.sector_size      = rd_u32_le(buf + ZINF_CKPT_OFF_SECTOR_SZ);
    ck.mirror_offset    = rd_u64_le(buf + ZINF_CKPT_OFF_MIRROR_OFF);
    ck.next_seq         = rd_u64_le(buf + ZINF_CKPT_OFF_NEXT_SEQ);
    ck.mirror_count     = buf[ZINF_CKPT_OFF_MIRROR_CNT];
    ck.metadata_sectors = buf[ZINF_CKPT_OFF_META_SECTS];
    ck.msg_write_pos    = rd_u16_le(buf + ZINF_CKPT_OFF_MSG_POS);

    if (ck.generation == 0u) return false;
    if (ck.sector_size != SECTOR_SIZE) return false;
    if (!cursor_in_range(ctx, ck.last_sector, ck.metadata_sectors,
                         ck.mirror_count, ck.mirror_offset)) {
        return false;
    }

    /* Validate message-log write position against the layout capacity */
    uint32_t msg_cap = (ck.metadata_sectors == 2u)
                       ? (uint32_t)ZINF_CKPT_INLINE_MSG_CAP
                       : (uint32_t)(ck.metadata_sectors - 2u) * ck.sector_size;
    if ((uint32_t)ck.msg_write_pos > msg_cap) return false;

    *out = ck;
    return true;
}

static void v5_build_checkpoint(uint8_t *buf, const zinf_ckpt_t *ck, const uint8_t *inline_msg) {
    memset(buf, 0, SECTOR_SIZE);
    buf[0] = META_MAGIC_B0;
    buf[1] = META_MAGIC_B1;
    buf[2] = META_MAGIC_B2;
    buf[3] = META_MAGIC_B3;
    wr_u16_le(buf + ZINF_CKPT_OFF_VERSION,    (uint16_t)META_FORMAT_VER);
    wr_u16_le(buf + ZINF_CKPT_OFF_FLAGS,      ck->flags);
    wr_u64_le(buf + ZINF_CKPT_OFF_GENERATION, ck->generation);
    wr_u64_le(buf + ZINF_CKPT_OFF_LAST_SECT,  ck->last_sector);
    wr_u32_le(buf + ZINF_CKPT_OFF_BOOT_SESS,  ck->boot_session);
    wr_u32_le(buf + ZINF_CKPT_OFF_SECTOR_SZ,  ck->sector_size);
    wr_u64_le(buf + ZINF_CKPT_OFF_MIRROR_OFF, ck->mirror_offset);
    wr_u64_le(buf + ZINF_CKPT_OFF_NEXT_SEQ,   ck->next_seq);
    buf[ZINF_CKPT_OFF_MIRROR_CNT] = ck->mirror_count;
    buf[ZINF_CKPT_OFF_META_SECTS] = ck->metadata_sectors;
    wr_u16_le(buf + ZINF_CKPT_OFF_MSG_POS,    ck->msg_write_pos);

    if (ck->metadata_sectors == 2u && inline_msg != NULL) {
        memcpy(buf + ZINF_CKPT_OFF_MSG_INLINE, inline_msg, ZINF_CKPT_INLINE_MSG_CAP);
    }

    uint32_t crc = zinf_crc32(buf, SECTOR_SIZE - 4u);
    wr_u32_le(buf + SECTOR_SIZE - 4u, crc);
}

/* -----------------------------------------------------------------------
   Legacy Format v4 parsing (for backwards-compatible reading & Studio export)
   ----------------------------------------------------------------------- */

static bool v4_read_best_slot(const uint8_t *buf, uint64_t *out_last,
                              uint16_t *out_ver, uint8_t *out_slot) {
    uint16_t best_ver  = 0u;
    uint64_t best_val  = 0u;
    uint8_t  best_slot = 0u;

    for (uint8_t i = 0; i < META_COPIES; i++) {
        uint16_t off = (uint16_t)(META_COPY_SLOT_BASE + i * META_COPY_STRIDE);
        uint64_t val = rd_u64_le(buf + off);
        uint16_t ver = rd_u16_le(buf + off + 8u);
        if (i == 0u || (uint16_t)(ver - best_ver) < 0x8000u) {
            best_ver  = ver;
            best_val  = val;
            best_slot = i;
        }
    }

    if (out_last) *out_last = best_val;
    if (out_ver)  *out_ver  = best_ver;
    if (out_slot) *out_slot = best_slot;
    return true;
}

static bool v4_validate_sector0(const zinf_ctx_t *ctx, const uint8_t *buf,
                                uint64_t *out_last, uint16_t *out_msg_pos) {
    if (!has_zinf_magic(buf)) return false;
    if (rd_u16_le(buf + 4u) != META_FORMAT_VER_V4) return false;
    if (buf[6] != 0u || buf[7] != 0u) return false;

    uint16_t msg_pos = rd_u16_le(buf + META_WRITE_POS_OFF);
    if (msg_pos > (uint16_t)MSG_LOG_TOTAL_CAP) return false;

    uint64_t best_val = 0u;
    v4_read_best_slot(buf, &best_val, NULL, NULL);

    uint64_t total = (ctx->driver) ? ctx->driver->total_sectors : 0u;
    if (total > 0u && best_val >= total) return false;

    if (out_last)    *out_last    = best_val;
    if (out_msg_pos) *out_msg_pos = msg_pos;
    return true;
}

/* -----------------------------------------------------------------------
   Volume open (non-destructive) and explicit format (Format v5)
   ----------------------------------------------------------------------- */

uint8_t log_open_volume(zinf_ctx_t *ctx, bool allow_legacy_v4) {
    if (!ctx || !ctx->driver) return STORAGE_ERR_PARAM;
    if (ctx->sector_size == 0u) ctx->sector_size = SECTOR_SIZE;
    if (ctx->sector_size != SECTOR_SIZE) return STORAGE_ERR_PARAM;

    /* Reuse a single sector buffer to keep embedded stack usage minimal. */
    uint8_t buf[SECTOR_SIZE];

    zinf_ckpt_t ck_a, ck_b;
    int  rc_a     = ctx_read_sector(ctx, ctx->log_sector, buf);
    bool valid_a  = (rc_a == DRIVER_OK) && v5_parse_checkpoint(ctx, buf, &ck_a);
    bool magic_a  = (rc_a == DRIVER_OK) && has_zinf_magic(buf);
    uint16_t ver_a = magic_a ? rd_u16_le(buf + 4u) : 0u;
    bool v4_valid  = false;
    uint64_t v4_last = 0u;
    uint16_t v4_msg  = 0u;
    if (!valid_a && magic_a && ver_a == META_FORMAT_VER_V4 && allow_legacy_v4) {
        v4_valid = v4_validate_sector0(ctx, buf, &v4_last, &v4_msg);
    }

    int  rc_b     = ctx_read_sector(ctx, ctx->log_sector + 1u, buf);
    bool valid_b  = (rc_b == DRIVER_OK) && v5_parse_checkpoint(ctx, buf, &ck_b);
    bool magic_b  = (rc_b == DRIVER_OK) && has_zinf_magic(buf);
    uint16_t ver_b = magic_b ? rd_u16_le(buf + 4u) : 0u;

    if (rc_a != DRIVER_OK && rc_b != DRIVER_OK)
        return STORAGE_ERR_DRIVER;

    if (valid_a || valid_b) {
        uint8_t best_slot = 0u;
        zinf_ckpt_t best;
        if (valid_a && valid_b) {
            if (ck_b.generation > ck_a.generation) {
                best_slot = 1u;
                best = ck_b;
            } else {
                best_slot = 0u;
                best = ck_a;
            }
        } else if (valid_a) {
            best_slot = 0u;
            best = ck_a;
        } else {
            best_slot = 1u;
            best = ck_b;
        }

        ctx->format_version   = META_FORMAT_VER;
        ctx->active_ckpt_slot = best_slot;
        ctx->is_open          = 1u;
        ctx->generation       = best.generation;
        ctx->last_sector      = best.last_sector;
        ctx->next_seq         = best.next_seq;
        ctx->boot_session     = allow_legacy_v4 ? best.boot_session : (best.boot_session + 1u);
        ctx->sector_size      = best.sector_size;
        ctx->mirror_count     = best.mirror_count;
        ctx->metadata_sectors = best.metadata_sectors;
        ctx->mirror_offset    = best.mirror_offset;
        ctx->raid_offset      = best.mirror_offset;
        ctx->msg_write_pos    = best.msg_write_pos;
        return STORAGE_OK;
    }

    /* Neither sector is a valid Format v5 checkpoint. Diagnose why without writing. */
    if (!magic_a && !magic_b) {
        return STORAGE_ERR_INVALID_FORMAT;
    }

    uint16_t ver = magic_a ? ver_a : ver_b;
    if (ver == META_FORMAT_VER) {
        /* Recognizable v5 magic, but both checkpoints failed validation */
        return STORAGE_ERR_CORRUPT;
    }

    if (ver == META_FORMAT_VER_V4 && magic_a) {
        if (!allow_legacy_v4) {
            return STORAGE_ERR_UNSUPPORTED_VERSION;
        }
        if (!v4_valid) {
            return STORAGE_ERR_CORRUPT;
        }
        ctx->format_version   = META_FORMAT_VER_V4;
        ctx->active_ckpt_slot = 0u;
        ctx->is_open          = 1u;
        ctx->generation       = 0u;
        ctx->last_sector      = v4_last;
        ctx->next_seq         = 0u;
        ctx->boot_session     = 0u;
        ctx->metadata_sectors = 2u;
        ctx->msg_write_pos    = v4_msg;
        return STORAGE_OK;
    }

    return STORAGE_ERR_UNSUPPORTED_VERSION;
}

uint8_t log_format_v5(zinf_ctx_t *ctx) {
    if (!ctx || !ctx->driver) return STORAGE_ERR_PARAM;

    if (ctx->sector_size == 0u) ctx->sector_size = SECTOR_SIZE;
    if (ctx->sector_size != SECTOR_SIZE) return STORAGE_ERR_PARAM;

    uint8_t meta_sects = (ctx->metadata_sectors >= 2u)
                         ? ctx->metadata_sectors
                         : (uint8_t)ZINF_METADATA_SECTORS;
    if (meta_sects < 2u) return STORAGE_ERR_PARAM;

    uint8_t mc = (ctx->mirror_count > 0u) ? ctx->mirror_count : (uint8_t)RAID_MIRRORS;
    if (mc == 0u || mc > MAX_MIRRORS) mc = (uint8_t)MAX_MIRRORS;

    uint64_t total = ctx->driver->total_sectors;
    if (total > 0u && total <= (uint64_t)meta_sects)
        return STORAGE_ERR_FULL;

    uint64_t offset = ctx->mirror_offset;
    if (offset == 0u) offset = ctx->raid_offset;
    if (offset == 0u && total > (uint64_t)meta_sects) {
        offset = (total - (uint64_t)meta_sects) / (uint64_t)mc;
    }
    if (mc > 1u && offset == 0u) return STORAGE_ERR_FULL;
    if (total > 0u && mc > 1u) {
        uint64_t max_offset = (total - (uint64_t)meta_sects) / (uint64_t)mc;
        if (offset > max_offset) offset = max_offset;
        if (offset == 0u) return STORAGE_ERR_FULL;
    }

    ctx->metadata_sectors = meta_sects;
    ctx->mirror_count     = mc;
    ctx->mirror_offset    = offset;
    ctx->raid_offset      = offset;

    uint8_t buf[SECTOR_SIZE];

    /* 1. Clear Checkpoint B (slot 1) and any dedicated message-log sectors first */
    memset(buf, 0, sizeof(buf));
    for (uint8_t s = 1u; s < meta_sects; s++) {
        if (ctx_write_sector(ctx, ctx->log_sector + (uint64_t)s, buf) != DRIVER_OK)
            return STORAGE_ERR_DRIVER;
    }
    uint8_t sync_rc = zinf_storage_sync(ctx);
    if (sync_rc != STORAGE_OK) return sync_rc;

    /* 2. Write initial Checkpoint A (slot 0, generation = 1) */
    zinf_ckpt_t ck;
    memset(&ck, 0, sizeof(ck));
    ck.flags            = (meta_sects == 2u) ? ZINF_CKPT_FLAG_MSG_INLINE : 0u;
    ck.generation       = 1u;
    ck.last_sector      = (uint64_t)(meta_sects - 1u);
    ck.boot_session     = 0u;
    ck.sector_size      = ctx->sector_size;
    ck.mirror_offset    = offset;
    ck.next_seq         = 0u;
    ck.mirror_count     = mc;
    ck.metadata_sectors = meta_sects;
    ck.msg_write_pos    = 0u;

    v5_build_checkpoint(buf, &ck, NULL);
    if (ctx_write_sector(ctx, ctx->log_sector, buf) != DRIVER_OK)
        return STORAGE_ERR_DRIVER;

    sync_rc = zinf_storage_sync(ctx);
    if (sync_rc != STORAGE_OK) return sync_rc;

    ctx->format_version   = META_FORMAT_VER;
    ctx->active_ckpt_slot = 0u;
    ctx->is_open          = 1u;
    ctx->generation       = 1u;
    ctx->last_sector      = ck.last_sector;
    ctx->next_seq         = 0u;
    ctx->boot_session     = 0u;
    ctx->msg_write_pos    = 0u;
    ctx->bad_sector_count = 0u;
    return STORAGE_OK;
}

uint8_t log_init_log_sector(zinf_ctx_t *ctx) {
    return log_format_v5(ctx);
}

/* -----------------------------------------------------------------------
   Metadata get/set & alternating checkpoint commit
   ----------------------------------------------------------------------- */

static uint8_t v5_commit_internal(zinf_ctx_t *ctx, uint64_t new_last_sector,
                                  uint64_t new_next_seq, uint16_t new_msg_pos,
                                  const uint8_t *inline_msg_override) {
    if (!ctx || !ctx->driver) return STORAGE_ERR_PARAM;

    if (ctx->boot_session == 0u) ctx->boot_session = 1u;

    uint8_t inline_copy[ZINF_CKPT_INLINE_MSG_CAP];
    const uint8_t *inline_ptr = inline_msg_override;

    if (ctx->metadata_sectors == 2u && inline_ptr == NULL) {
        uint8_t prev[SECTOR_SIZE];
        if (ctx_read_sector(ctx, ctx->log_sector + (uint64_t)ctx->active_ckpt_slot, prev) == DRIVER_OK) {
            memcpy(inline_copy, prev + ZINF_CKPT_OFF_MSG_INLINE, sizeof(inline_copy));
        } else {
            memset(inline_copy, 0, sizeof(inline_copy));
        }
        inline_ptr = inline_copy;
    }

    zinf_ckpt_t ck;
    ck.flags            = (ctx->metadata_sectors == 2u) ? ZINF_CKPT_FLAG_MSG_INLINE : 0u;
    ck.generation       = ctx->generation + 1u;
    ck.last_sector      = new_last_sector;
    ck.boot_session     = ctx->boot_session;
    ck.sector_size      = ctx->sector_size ? ctx->sector_size : SECTOR_SIZE;
    ck.mirror_offset    = ctx->mirror_offset;
    ck.next_seq         = new_next_seq;
    ck.mirror_count     = ctx->mirror_count;
    ck.metadata_sectors = ctx->metadata_sectors;
    ck.msg_write_pos    = new_msg_pos;

    uint8_t next_slot = (uint8_t)(ctx->active_ckpt_slot ^ 1u);
    uint8_t buf[SECTOR_SIZE];
    v5_build_checkpoint(buf, &ck, inline_ptr);

    if (ctx_write_sector(ctx, ctx->log_sector + (uint64_t)next_slot, buf) != DRIVER_OK)
        return STORAGE_ERR_DRIVER;

    /* Barrier 2: checkpoint must be durable before updating RAM state or acknowledging */
    uint8_t sync_rc = zinf_storage_sync(ctx);
    if (sync_rc != STORAGE_OK)
        return sync_rc;

    ctx->active_ckpt_slot = next_slot;
    ctx->generation       = ck.generation;
    ctx->last_sector      = new_last_sector;
    ctx->next_seq         = new_next_seq;
    ctx->msg_write_pos    = new_msg_pos;
    return STORAGE_OK;
}

uint8_t zinf_storage_write_next_checkpoint(zinf_ctx_t *ctx, uint64_t new_last_sector,
                                           uint64_t new_next_seq, uint8_t *out_next_slot,
                                           uint64_t *out_next_gen) {
    if (!ctx || !ctx->driver || !out_next_slot || !out_next_gen) return STORAGE_ERR_PARAM;
    if (ctx->format_version != META_FORMAT_VER) return STORAGE_ERR_UNSUPPORTED_VERSION;

    if (ctx->boot_session == 0u) ctx->boot_session = 1u;

    uint8_t inline_copy[ZINF_CKPT_INLINE_MSG_CAP];
    const uint8_t *inline_ptr = NULL;
    if (ctx->metadata_sectors == 2u) {
        uint8_t prev[SECTOR_SIZE];
        if (ctx_read_sector(ctx, ctx->log_sector + (uint64_t)ctx->active_ckpt_slot, prev) == DRIVER_OK) {
            memcpy(inline_copy, prev + ZINF_CKPT_OFF_MSG_INLINE, sizeof(inline_copy));
        } else {
            memset(inline_copy, 0, sizeof(inline_copy));
        }
        inline_ptr = inline_copy;
    }

    zinf_ckpt_t ck;
    ck.flags            = (ctx->metadata_sectors == 2u) ? ZINF_CKPT_FLAG_MSG_INLINE : 0u;
    ck.generation       = ctx->generation + 1u;
    ck.last_sector      = new_last_sector;
    ck.boot_session     = ctx->boot_session;
    ck.sector_size      = ctx->sector_size ? ctx->sector_size : SECTOR_SIZE;
    ck.mirror_offset    = ctx->mirror_offset;
    ck.next_seq         = new_next_seq;
    ck.mirror_count     = ctx->mirror_count;
    ck.metadata_sectors = ctx->metadata_sectors;
    ck.msg_write_pos    = ctx->msg_write_pos;

    uint8_t next_slot = (uint8_t)(ctx->active_ckpt_slot ^ 1u);
    uint8_t buf[SECTOR_SIZE];
    v5_build_checkpoint(buf, &ck, inline_ptr);

    if (ctx_write_sector(ctx, ctx->log_sector + (uint64_t)next_slot, buf) != DRIVER_OK)
        return STORAGE_ERR_DRIVER;

    *out_next_slot = next_slot;
    *out_next_gen  = ck.generation;
    return STORAGE_OK;
}

void zinf_storage_finalize_checkpoint(zinf_ctx_t *ctx, uint8_t next_slot,
                                      uint64_t next_gen, uint64_t new_last_sector,
                                      uint64_t new_next_seq) {
    if (!ctx) return;
    ctx->active_ckpt_slot = next_slot;
    ctx->generation       = next_gen;
    ctx->last_sector      = new_last_sector;
    ctx->next_seq         = new_next_seq;
}

uint8_t zinf_storage_commit_checkpoint(zinf_ctx_t *ctx, uint64_t new_last_sector, uint64_t new_next_seq) {
    if (!ctx) return STORAGE_ERR_PARAM;
    if (ctx->format_version == META_FORMAT_VER) {
        return v5_commit_internal(ctx, new_last_sector, new_next_seq, ctx->msg_write_pos, NULL);
    }
    return log_set_last_sector(ctx, &new_last_sector);
}

/* Refresh on-disk metadata into ctx (reads both v5 checkpoints, falling back to legacy v4). */
static uint8_t refresh_metadata_state(zinf_ctx_t *ctx, uint64_t *last_out) {
    uint8_t buf_a[SECTOR_SIZE];
    uint8_t buf_b[SECTOR_SIZE];
    int rc_a = ctx_read_sector(ctx, ctx->log_sector, buf_a);
    int rc_b = ctx_read_sector(ctx, ctx->log_sector + 1u, buf_b);

    if (rc_a != DRIVER_OK && rc_b != DRIVER_OK)
        return STORAGE_ERR_DRIVER;

    zinf_ckpt_t ck_a, ck_b;
    bool valid_a = (rc_a == DRIVER_OK) && v5_parse_checkpoint(ctx, buf_a, &ck_a);
    bool valid_b = (rc_b == DRIVER_OK) && v5_parse_checkpoint(ctx, buf_b, &ck_b);

    if (valid_a || valid_b) {
        uint8_t best_slot = 0u;
        zinf_ckpt_t best;
        if (valid_a && valid_b) {
            if (ck_b.generation > ck_a.generation) {
                best_slot = 1u;
                best = ck_b;
            } else {
                best_slot = 0u;
                best = ck_a;
            }
        } else if (valid_a) {
            best_slot = 0u;
            best = ck_a;
        } else {
            best_slot = 1u;
            best = ck_b;
        }

        ctx->format_version   = META_FORMAT_VER;
        ctx->active_ckpt_slot = best_slot;
        ctx->generation       = best.generation;
        ctx->last_sector      = best.last_sector;
        ctx->next_seq         = best.next_seq;
        ctx->msg_write_pos    = best.msg_write_pos;
        if (ctx->boot_session == 0u) ctx->boot_session = best.boot_session;
        if (last_out) *last_out = best.last_sector;
        return STORAGE_OK;
    }

    /* Fallback for legacy v4 images (including raw v4 metadata in legacy tests) */
    if (rc_a == DRIVER_OK) {
        uint64_t best_val = 0u;
        v4_read_best_slot(buf_a, &best_val, NULL, NULL);
        ctx->format_version = META_FORMAT_VER_V4;
        ctx->last_sector    = best_val;
        ctx->msg_write_pos  = rd_u16_le(buf_a + META_WRITE_POS_OFF);
        if (last_out) *last_out = best_val;
        return STORAGE_OK;
    }

    return STORAGE_ERR_CORRUPT;
}

uint8_t log_get_last_sector(zinf_ctx_t *ctx, uint64_t *last_sector) {
    if (!ctx || !last_sector) return STORAGE_ERR_PARAM;
    return refresh_metadata_state(ctx, last_sector);
}

uint8_t log_set_last_sector(zinf_ctx_t *ctx, const uint64_t *last_sector) {
    if (!ctx || !last_sector) return STORAGE_ERR_PARAM;

    /* Ensure we have current on-disk state */
    uint64_t cur = 0u;
    uint8_t rc = refresh_metadata_state(ctx, &cur);
    if (rc != STORAGE_OK) return rc;

    if (ctx->format_version == META_FORMAT_VER) {
        return v5_commit_internal(ctx, *last_sector, ctx->next_seq, ctx->msg_write_pos, NULL);
    }

    /* Legacy v4 round-robin update */
    uint8_t buf[SECTOR_SIZE];
    if (ctx_read_sector(ctx, ctx->log_sector, buf) != DRIVER_OK)
        return STORAGE_ERR_DRIVER;

    uint16_t max_ver  = 0u;
    uint8_t  max_slot = 0u;
    v4_read_best_slot(buf, NULL, &max_ver, &max_slot);

    uint8_t  next_slot = (uint8_t)((max_slot + 1u) % META_COPIES);
    uint16_t next_ver  = (uint16_t)(max_ver + 1u);
    uint16_t off       = (uint16_t)(META_COPY_SLOT_BASE + next_slot * META_COPY_STRIDE);

    wr_u64_le(buf + off, *last_sector);
    wr_u16_le(buf + off + 8u, next_ver);

    if (ctx_write_sector(ctx, ctx->log_sector, buf) != DRIVER_OK)
        return STORAGE_ERR_DRIVER;
    rc = zinf_storage_sync(ctx);
    if (rc != STORAGE_OK) return rc;

    ctx->last_sector = *last_sector;
    return STORAGE_OK;
}

/* -----------------------------------------------------------------------
   Message log (crash-safe in v5, legacy-compatible in v4)
   ----------------------------------------------------------------------- */

uint8_t log_save_msg(zinf_ctx_t *ctx, uint8_t msg) {
    if (!ctx || !ctx->driver) return STORAGE_ERR_PARAM;

    uint64_t cur_last = 0u;
    uint8_t rc = refresh_metadata_state(ctx, &cur_last);
    if (rc != STORAGE_OK) return rc;

    if (ctx->format_version == META_FORMAT_VER) {
        uint16_t cap = zinf_msg_log_capacity(ctx);
        uint16_t pos = ctx->msg_write_pos;
        if (pos >= cap) return STORAGE_ERR_LOG_FULL;

        if (ctx->metadata_sectors == 2u) {
            /* Inline message log replicated atomically inside alternating checkpoints */
            uint8_t active_buf[SECTOR_SIZE];
            if (ctx_read_sector(ctx, ctx->log_sector + (uint64_t)ctx->active_ckpt_slot, active_buf) != DRIVER_OK)
                return STORAGE_ERR_DRIVER;

            uint8_t inline_msg[ZINF_CKPT_INLINE_MSG_CAP];
            memcpy(inline_msg, active_buf + ZINF_CKPT_OFF_MSG_INLINE, sizeof(inline_msg));
            inline_msg[pos] = msg;

            return v5_commit_internal(ctx, cur_last, ctx->next_seq, (uint16_t)(pos + 1u), inline_msg);
        } else {
            /* Dedicated message-log sectors at log_sector + 2 .. log_sector + metadata_sectors - 1 */
            uint64_t target_sector = ctx->log_sector + 2u + (uint64_t)(pos / ctx->sector_size);
            uint16_t offset        = (uint16_t)(pos % ctx->sector_size);
            uint8_t  sec[SECTOR_SIZE];

            if (ctx_read_sector(ctx, target_sector, sec) != DRIVER_OK)
                return STORAGE_ERR_DRIVER;
            sec[offset] = msg;
            if (ctx_write_sector(ctx, target_sector, sec) != DRIVER_OK)
                return STORAGE_ERR_DRIVER;

            rc = zinf_storage_sync(ctx);
            if (rc != STORAGE_OK) return rc;

            return v5_commit_internal(ctx, cur_last, ctx->next_seq, (uint16_t)(pos + 1u), NULL);
        }
    }

    /* Legacy v4 message log */
    uint8_t buffer[SECTOR_SIZE];
    if (ctx_read_sector(ctx, ctx->log_sector, buffer) != DRIVER_OK)
        return STORAGE_ERR_DRIVER;

    uint16_t pos = rd_u16_le(&buffer[META_WRITE_POS_OFF]);
    if (pos >= (uint16_t)MSG_LOG_TOTAL_CAP)
        return STORAGE_ERR_LOG_FULL;

    uint64_t target_sector;
    uint16_t offset_in_sector;
    if (pos < (uint16_t)MSG_LOG_CAP_S0) {
        target_sector    = ctx->log_sector;
        offset_in_sector = (uint16_t)(META_HDR_SIZE + pos);
    } else {
        target_sector    = ctx->log_sector + 1u;
        offset_in_sector = (uint16_t)(pos - MSG_LOG_CAP_S0);
    }

    if (ctx_read_sector(ctx, target_sector, buffer) != DRIVER_OK)
        return STORAGE_ERR_DRIVER;
    buffer[offset_in_sector] = msg;
    if (ctx_write_sector(ctx, target_sector, buffer) != DRIVER_OK)
        return STORAGE_ERR_DRIVER;

    pos++;
    if (ctx_read_sector(ctx, ctx->log_sector, buffer) != DRIVER_OK)
        return STORAGE_ERR_DRIVER;
    wr_u16_le(&buffer[META_WRITE_POS_OFF], pos);
    if (ctx_write_sector(ctx, ctx->log_sector, buffer) != DRIVER_OK)
        return STORAGE_ERR_DRIVER;

    return zinf_storage_sync(ctx);
}

/* -----------------------------------------------------------------------
   Bounds check & per-mirror write helpers (shared by sync and async paths)
   ----------------------------------------------------------------------- */

uint8_t zinf_storage_bounds_check(const zinf_ctx_t *ctx, uint64_t base_cursor, size_t num_chunks) {
    if (!ctx || !ctx->driver || ctx->mirror_count == 0u) return STORAGE_ERR_PARAM;
    if (num_chunks == 0u) return STORAGE_OK;

    uint64_t last_mirror = (uint64_t)(ctx->mirror_count - 1u);
    if (last_mirror > 0u && ctx->mirror_offset > UINT64_MAX / last_mirror)
        return STORAGE_ERR_FULL;
    uint64_t mirror_span = last_mirror * ctx->mirror_offset;

    if (base_cursor > UINT64_MAX - mirror_span ||
        (uint64_t)(num_chunks - 1u) > UINT64_MAX - mirror_span - base_cursor)
        return STORAGE_ERR_FULL;

    uint64_t last_m0 = base_cursor + (uint64_t)(num_chunks - 1u);

    /* Guard 1: mirror-0 must not cross into mirror-1's address space. */
    if (ctx->mirror_count > 1u && ctx->mirror_offset > 0u) {
        if (last_m0 >= ctx->metadata_sectors &&
            last_m0 - ctx->metadata_sectors >= ctx->mirror_offset)
            return STORAGE_ERR_FULL;
    }

    /* Guard 2: last sector of the furthest mirror must fit within the device. */
    if (ctx->driver->total_sectors > 0u) {
        uint64_t last_phys = last_m0 + mirror_span;
        if (last_phys >= ctx->driver->total_sectors)
            return STORAGE_ERR_FULL;
    }

    return STORAGE_OK;
}

uint8_t zinf_storage_write_mirror(zinf_ctx_t *ctx, uint64_t logical_sector, uint8_t mirror,
                                  const uint8_t *sector_buf, uint8_t *written_out, uint8_t *degraded_out) {
    if (!ctx || !sector_buf) return STORAGE_ERR_PARAM;
    uint64_t phys = logical_sector + (uint64_t)mirror * ctx->mirror_offset;
    if (zinf_is_bad_sector(ctx, phys)) {
        if (degraded_out) *degraded_out = 1u;
        return STORAGE_OK;
    }
    if (ctx_write_sector(ctx, phys, sector_buf) != DRIVER_OK)
        return STORAGE_ERR_DRIVER;
    if (written_out) *written_out = 1u;
    return STORAGE_OK;
}

/* -----------------------------------------------------------------------
   Typed framed record stream sector (0x82) helpers
   ----------------------------------------------------------------------- */

void zinf_typed_sector_begin(uint8_t *sector_buf, uint32_t boot_session, uint64_t first_seq) {
    memset(sector_buf, 0, SECTOR_SIZE);
    sector_buf[0] = ZINF_HDR_TYPED_RECORDS;
    uint8_t *p = sector_buf + HEADER_SIZE;
    wr_u32_le(p + 0u, boot_session);
    wr_u64_le(p + 4u, first_seq);
    wr_u16_le(p + 12u, 0u); /* record_count */
    wr_u16_le(p + 14u, 0u); /* used_bytes   */
}

bool zinf_typed_sector_append(uint8_t *sector_buf, uint8_t type_id,
                              const void *wire_data, uint16_t wire_len,
                              uint8_t time_base, uint64_t ts_val) {
    if (!sector_buf || type_id == 0u || (!wire_data && wire_len > 0u)) return false;
    if (time_base > ZINF_TIME_BOOT_US) return false;

    uint8_t *p = sector_buf + HEADER_SIZE;
    uint16_t count = rd_u16_le(p + 12u);
    uint16_t used  = rd_u16_le(p + 14u);

    uint16_t ts_bytes  = (time_base != ZINF_TIME_NONE) ? (uint16_t)ZINF_TYPED_TS_SIZE : 0u;
    uint32_t rec_total = (uint32_t)ZINF_TYPED_REC_HDR_SIZE + (uint32_t)ts_bytes + (uint32_t)wire_len;
    uint32_t max_data  = (uint32_t)PAYLOAD_SIZE - (uint32_t)ZINF_TYPED_SECT_HDR_SIZE;

    if ((uint32_t)used + rec_total > max_data) return false;
    if (count == 0xFFFFu) return false;

    uint8_t *dst = p + ZINF_TYPED_SECT_HDR_SIZE + used;
    dst[0] = type_id;
    dst[1] = (uint8_t)(time_base & ZINF_TIME_MASK);
    wr_u16_le(dst + 2u, wire_len);
    size_t off = ZINF_TYPED_REC_HDR_SIZE;
    if (ts_bytes > 0u) {
        wr_u64_le(dst + off, ts_val);
        off += ts_bytes;
    }
    if (wire_len > 0u) {
        memcpy(dst + off, wire_data, wire_len);
    }

    wr_u16_le(p + 12u, (uint16_t)(count + 1u));
    wr_u16_le(p + 14u, (uint16_t)(used + rec_total));
    return true;
}

uint16_t zinf_typed_sector_count(const uint8_t *sector_buf) {
    if (!sector_buf) return 0u;
    return rd_u16_le(sector_buf + HEADER_SIZE + 12u);
}

void zinf_typed_sector_finish(uint8_t *sector_buf) {
    uint32_t crc = zinf_crc32(sector_buf, HEADER_SIZE + PAYLOAD_SIZE);
    wr_u32_le(sector_buf + SECTOR_SIZE - 4u, crc);
}

/* -----------------------------------------------------------------------
   Synchronous RAID write with durability barriers
   ----------------------------------------------------------------------- */

static uint8_t write_batch(zinf_ctx_t *ctx, uint8_t *buffer, size_t len, uint8_t header, size_t record_size) {
    if (!ctx || !buffer) return STORAGE_ERR_PARAM;

    uint64_t last_log_index = 0u;
    uint8_t  rc = log_get_last_sector(ctx, &last_log_index);
    if (rc != STORAGE_OK) return rc;

    if (!len) return STORAGE_OK;
    size_t capacity = PAYLOAD_SIZE;
    if (record_size) {
        capacity = ((PAYLOAD_SIZE - 2u) / record_size) * record_size;
        if (!capacity || len % record_size) return STORAGE_ERR_PARAM;
    }
    size_t num_chunks = 1u + (len - 1u) / capacity;

    if (last_log_index == UINT64_MAX) return STORAGE_ERR_FULL;
    uint64_t base_write_cursor = last_log_index + 1u;

    rc = zinf_storage_bounds_check(ctx, base_write_cursor, num_chunks);
    if (rc != STORAGE_OK) return rc;

    uint8_t degraded = 0u;
    uint8_t sector[SECTOR_SIZE];
    for (size_t i = 0; i < num_chunks; i++) {
        size_t offset = i * capacity;
        size_t count = len - offset < capacity ? len - offset : capacity;
        memset(sector, 0, sizeof(sector));
        sector[0] = header;
        memcpy(sector + HEADER_SIZE, buffer + offset, count);
        if (record_size) {
            uint16_t records = (uint16_t)(count / record_size);
            sector[SECTOR_SIZE - 6] = (uint8_t)records;
            sector[SECTOR_SIZE - 5] = (uint8_t)(records >> 8);
        }
        uint32_t crc = zinf_crc32(sector, HEADER_SIZE + PAYLOAD_SIZE);
        wr_u32_le(sector + SECTOR_SIZE - 4u, crc);

        uint8_t written = 0u;
        for (uint8_t m = 0; m < ctx->mirror_count; m++) {
            uint8_t mrc = zinf_storage_write_mirror(ctx, base_write_cursor + i, m, sector, &written, &degraded);
            if (mrc != STORAGE_OK) return mrc;
        }
        if (!written) return STORAGE_ERR_DRIVER;
    }

    /* Barrier 1: synchronize mirrored data before publishing the next checkpoint */
    rc = zinf_storage_sync(ctx);
    if (rc != STORAGE_OK) return rc;

    uint64_t new_last = base_write_cursor + (uint64_t)num_chunks - 1u;
    uint64_t added_records = record_size ? (uint64_t)(len / record_size) : 0u;
    uint8_t  set_rc = zinf_storage_commit_checkpoint(ctx, new_last, ctx->next_seq + added_records);
    if (set_rc != STORAGE_OK) return set_rc;
    return degraded ? STORAGE_WARN_DEGRADED : STORAGE_OK;
}

uint8_t log_raid_u8bit_values(zinf_ctx_t *ctx, uint8_t *buffer, size_t len, uint8_t *header) {
    if (!header) return STORAGE_ERR_PARAM;
    return write_batch(ctx, buffer, len, *header, 0);
}

uint8_t log_sensor_records(zinf_ctx_t *ctx, uint8_t *buffer, size_t len, size_t record_size) {
    return write_batch(ctx, buffer, len, ZINF_HDR_COUNTED_SENSOR, record_size);
}
