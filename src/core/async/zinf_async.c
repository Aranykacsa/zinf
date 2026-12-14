#include "zinf_async.h"
#include "storage.h"
#include "driver.h"

#include <string.h>

/* -----------------------------------------------------------------------
   Internal ring & locking helpers
   ----------------------------------------------------------------------- */

/* Per-record internal header stored inside caller's workspace ring:
 *   [0]    type_id   (uint8)
 *   [1]    time_base (uint8)
 *   [2..3] wire_len  (uint16 LE)
 *   [4..7] batch_id  (uint32 LE)
 * Followed by:
 *   optional 8-byte timestamp (uint64 LE, when time_base != ZINF_TIME_NONE)
 *   wire_len bytes of wire payload
 */
#define RING_REC_HDR_SIZE 8u

static inline uint16_t rd16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

static inline uint64_t rd64(const uint8_t *p) {
    return (uint64_t)p[0]
         | ((uint64_t)p[1] << 8)
         | ((uint64_t)p[2] << 16)
         | ((uint64_t)p[3] << 24)
         | ((uint64_t)p[4] << 32)
         | ((uint64_t)p[5] << 40)
         | ((uint64_t)p[6] << 48)
         | ((uint64_t)p[7] << 56);
}

static inline void wr16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static inline void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline void wr64(uint8_t *p, uint64_t v) {
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
    p[4] = (uint8_t)((v >> 32) & 0xFFu);
    p[5] = (uint8_t)((v >> 40) & 0xFFu);
    p[6] = (uint8_t)((v >> 48) & 0xFFu);
    p[7] = (uint8_t)((v >> 56) & 0xFFu);
}

static inline uint32_t lock_irq(const zinf_logger_t *log) {
    if (log->lock_ops.irq_lock)
        return log->lock_ops.irq_lock(log->lock_ops.lock_ctx);
    return 0u;
}

static inline void unlock_irq(const zinf_logger_t *log, uint32_t key) {
    if (log->lock_ops.irq_unlock)
        log->lock_ops.irq_unlock(log->lock_ops.lock_ctx, key);
}

static inline void lock_io(zinf_logger_t *log) {
    if (log->lock_ops.io_lock)
        log->lock_ops.io_lock(log->lock_ops.lock_ctx);
}

static inline void unlock_io(zinf_logger_t *log) {
    if (log->lock_ops.io_unlock)
        log->lock_ops.io_unlock(log->lock_ops.lock_ctx);
}

static inline void notify_worker(zinf_logger_t *log) {
    if (log->lock_ops.notify_work)
        log->lock_ops.notify_work(log->lock_ops.lock_ctx);
}

static size_t ring_write_bytes(zinf_logger_t *log, size_t pos, const void *src, size_t len) {
    if (len == 0u) return pos;
    const uint8_t *s = (const uint8_t *)src;
    size_t first = log->ring_cap - pos;
    if (first > len) first = len;
    memcpy(log->ring_buf + pos, s, first);
    if (len > first) {
        memcpy(log->ring_buf, s + first, len - first);
    }
    return (pos + len) % log->ring_cap;
}

static size_t ring_read_bytes(const zinf_logger_t *log, size_t pos, void *dst, size_t len) {
    if (len == 0u) return pos;
    uint8_t *d = (uint8_t *)dst;
    size_t first = log->ring_cap - pos;
    if (first > len) first = len;
    memcpy(d, log->ring_buf + pos, first);
    if (len > first) {
        memcpy(d + first, log->ring_buf, len - first);
    }
    return (pos + len) % log->ring_cap;
}

static zinf_pending_batch_t *pending_at(zinf_logger_t *log, uint8_t offset) {
    uint8_t idx = (uint8_t)((log->pending_head + offset) % ZINF_MAX_PENDING_BATCHES);
    return &log->pending[idx];
}

static const zinf_pending_batch_t *pending_at_const(const zinf_logger_t *log, uint8_t offset) {
    uint8_t idx = (uint8_t)((log->pending_head + offset) % ZINF_MAX_PENDING_BATCHES);
    return &log->pending[idx];
}

static void record_history_locked(zinf_logger_t *log, const zinf_batch_result_t *res) {
    uint8_t slot;
    if (log->history_count < ZINF_BATCH_HISTORY_SIZE) {
        slot = (uint8_t)((log->history_head + log->history_count) % ZINF_BATCH_HISTORY_SIZE);
        log->history_count++;
    } else {
        slot = log->history_head;
        log->history_head = (uint8_t)((log->history_head + 1u) % ZINF_BATCH_HISTORY_SIZE);
    }
    log->history[slot]     = *res;
    log->last_completed_id = res->id;
}

/* Complete or fail the currently active batch, free its workspace bytes,
 * record history, reset FSM to IDLE, and invoke on_complete outside irq_lock. */
static void finish_active_batch(zinf_logger_t *log, uint8_t state, uint8_t status, uint32_t committed_recs) {
    zinf_batch_result_t res;
    res.id                = log->active_id;
    res.state             = state;
    res.status            = status;
    res.records_committed = committed_recs;

    uint32_t key = lock_irq(log);
    if (log->pending_count > 0u && log->pending[log->pending_head].id == log->active_id) {
        size_t bytes = log->pending[log->pending_head].byte_len;
        log->ring_tail    = (log->ring_tail + bytes) % log->ring_cap;
        log->ring_used   -= bytes;
        log->pending_head = (uint8_t)((log->pending_head + 1u) % ZINF_MAX_PENDING_BATCHES);
        log->pending_count--;
    }
    record_history_locked(log, &res);
    unlock_irq(log, key);

    log->fsm       = ZINF_FSM_IDLE;
    log->active_id = 0u;

    if (log->on_complete) {
        log->on_complete(&res, log->complete_ctx);
    }
}

/* Count exact number of 0x82 sectors needed for the active batch without modifying state. */
static size_t count_sectors_for_active_batch(const zinf_logger_t *log) {
    size_t   cursor   = log->active_ring_cursor;
    size_t   sectors  = 0u;
    uint32_t used_cur = 0u;
    const uint32_t max_data = (uint32_t)PAYLOAD_SIZE - (uint32_t)ZINF_TYPED_SECT_HDR_SIZE;

    for (uint32_t i = 0u; i < log->active_total_recs; i++) {
        uint8_t hdr[RING_REC_HDR_SIZE];
        cursor = ring_read_bytes(log, cursor, hdr, sizeof(hdr));
        uint8_t  tb       = hdr[1];
        uint16_t wire_len = rd16(hdr + 2u);
        uint16_t ts_bytes = (tb != ZINF_TIME_NONE) ? (uint16_t)ZINF_TYPED_TS_SIZE : 0u;

        cursor = (cursor + ts_bytes + wire_len) % log->ring_cap;

        uint32_t on_disk = (uint32_t)ZINF_TYPED_REC_HDR_SIZE + (uint32_t)ts_bytes + (uint32_t)wire_len;
        if (sectors == 0u || used_cur + on_disk > max_data) {
            sectors++;
            used_cur = on_disk;
        } else {
            used_cur += on_disk;
        }
    }
    return sectors;
}

/* Pack as many remaining records from the active batch as fit into log->sector_buf. */
static uint32_t pack_next_sector(zinf_logger_t *log) {
    uint32_t boot_sess = log->ctx->boot_session ? log->ctx->boot_session : 1u;
    zinf_typed_sector_begin(log->sector_buf, boot_sess, log->active_next_seq_cursor);

    uint32_t packed = 0u;
    uint8_t  wire_tmp[ZINF_TYPED_MAX_WIRE_SIZE];

    while (log->active_done_recs + packed < log->active_total_recs) {
        size_t  peek_pos = log->active_ring_cursor;
        uint8_t hdr[RING_REC_HDR_SIZE];
        peek_pos = ring_read_bytes(log, peek_pos, hdr, sizeof(hdr));

        uint8_t  type_id  = hdr[0];
        uint8_t  tb       = hdr[1];
        uint16_t wire_len = rd16(hdr + 2u);
        uint64_t ts_val   = 0u;

        if (tb != ZINF_TIME_NONE) {
            uint8_t ts_buf[8];
            peek_pos = ring_read_bytes(log, peek_pos, ts_buf, sizeof(ts_buf));
            ts_val = rd64(ts_buf);
        }
        if (wire_len > sizeof(wire_tmp)) break;
        if (wire_len > 0u) {
            peek_pos = ring_read_bytes(log, peek_pos, wire_tmp, wire_len);
        }

        if (!zinf_typed_sector_append(log->sector_buf, type_id, wire_tmp, wire_len, tb, ts_val)) {
            break; /* Sector full; leave record for the next sector */
        }

        log->active_ring_cursor = peek_pos;
        packed++;
    }

    zinf_typed_sector_finish(log->sector_buf);
    log->active_sector_recs      = packed;
    log->active_next_seq_cursor += packed;
    log->active_mirror           = 0u;
    log->active_sector_written   = 0u;
    return packed;
}

/* -----------------------------------------------------------------------
   Public API
   ----------------------------------------------------------------------- */

uint8_t zinf_logger_init(zinf_logger_t *log, const zinf_logger_cfg_t *cfg) {
    if (!log || !cfg || !cfg->ctx || !cfg->workspace) return STORAGE_ERR_PARAM;
    if (cfg->workspace_size < ZINF_WORKSPACE_MIN_SIZE) return STORAGE_ERR_PARAM;
    if (!cfg->ctx->driver) return STORAGE_ERR_PARAM;
    if (!cfg->ctx->is_open) return STORAGE_ERR_NOT_OPEN;
    if (cfg->ctx->format_version != META_FORMAT_VER) return STORAGE_ERR_UNSUPPORTED_VERSION;

    memset(log, 0, sizeof(*log));
    log->ctx           = cfg->ctx;
    log->ring_buf      = (uint8_t *)cfg->workspace;
    log->ring_cap      = cfg->workspace_size;
    log->next_batch_id = 1u;
    log->on_complete   = cfg->on_complete;
    log->complete_ctx  = cfg->complete_ctx;
    log->lock_ops      = cfg->lock_ops;
    log->fsm           = ZINF_FSM_IDLE;
    return STORAGE_OK;
}

uint8_t zinf_submit(zinf_logger_t *log, uint8_t type_id,
                    const void *wire_data, uint16_t wire_len,
                    const zinf_timestamp_t *ts, zinf_batch_id_t *out_batch_id) {
    if (!log || type_id == 0u || !wire_data || wire_len == 0u) return STORAGE_ERR_PARAM;
    if (wire_len > (uint16_t)ZINF_TYPED_MAX_WIRE_SIZE) return STORAGE_ERR_PARAM;

    uint8_t  tb = ts ? ts->time_base : (uint8_t)ZINF_TIME_NONE;
    uint64_t tv = ts ? ts->value : 0u;
    if (tb > ZINF_TIME_BOOT_US) return STORAGE_ERR_PARAM;

    size_t ts_bytes   = (tb != ZINF_TIME_NONE) ? (size_t)ZINF_TYPED_TS_SIZE : 0u;
    size_t entry_size = (size_t)RING_REC_HDR_SIZE + ts_bytes + (size_t)wire_len;
    size_t disk_est   = (size_t)ZINF_TYPED_REC_HDR_SIZE + ts_bytes + (size_t)wire_len;

    bool should_notify = false;
    zinf_batch_id_t assigned_id = 0u;

    uint32_t key = lock_irq(log);

    if (log->closing || log->closed) {
        unlock_irq(log, key);
        return STORAGE_ERR_CLOSED;
    }

    /* Check workspace capacity first — reject immediately without disturbing prior data */
    if (entry_size > log->ring_cap - log->ring_used) {
        unlock_irq(log, key);
        return STORAGE_ERR_QUEUE_FULL;
    }

    zinf_pending_batch_t *batch = NULL;
    if (log->open_batch_id != 0u && log->pending_count > 0u) {
        batch = pending_at(log, (uint8_t)(log->pending_count - 1u));
        if (batch->id != log->open_batch_id || batch->sealed) {
            batch = NULL;
        }
    }

    if (!batch) {
        if (log->pending_count >= ZINF_MAX_PENDING_BATCHES) {
            unlock_irq(log, key);
            return STORAGE_ERR_QUEUE_FULL;
        }
        batch = pending_at(log, log->pending_count);
        log->pending_count++;

        zinf_batch_id_t id = log->next_batch_id++;
        if (log->next_batch_id == 0u) log->next_batch_id = 1u;
        batch->id           = id;
        batch->record_count = 0u;
        batch->byte_len     = 0u;
        batch->payload_est  = 0u;
        batch->sealed       = 0u;
        log->open_batch_id  = id;
    }

    assigned_id = batch->id;

    uint8_t hdr[RING_REC_HDR_SIZE];
    hdr[0] = type_id;
    hdr[1] = tb;
    wr16(hdr + 2u, wire_len);
    wr32(hdr + 4u, assigned_id);

    size_t pos = log->ring_head;
    pos = ring_write_bytes(log, pos, hdr, sizeof(hdr));
    if (ts_bytes > 0u) {
        uint8_t ts_buf[8];
        wr64(ts_buf, tv);
        pos = ring_write_bytes(log, pos, ts_buf, sizeof(ts_buf));
    }
    if (wire_len > 0u) {
        pos = ring_write_bytes(log, pos, wire_data, wire_len);
    }

    log->ring_head      = pos;
    log->ring_used     += entry_size;
    batch->record_count++;
    batch->byte_len    += entry_size;
    batch->payload_est += disk_est;

    /* Auto-seal when the open batch fills a sector worth of payload so steady
       streams commit incrementally without requiring manual flush calls. */
    if (batch->payload_est >= (size_t)(PAYLOAD_SIZE - ZINF_TYPED_SECT_HDR_SIZE)) {
        batch->sealed      = 1u;
        log->open_batch_id = 0u;
        should_notify      = true;
    }

    unlock_irq(log, key);

    if (out_batch_id) *out_batch_id = assigned_id;
    if (should_notify) notify_worker(log);
    return STORAGE_OK;
}

uint8_t zinf_request_flush(zinf_logger_t *log, zinf_batch_id_t *out_batch_id) {
    if (!log) return STORAGE_ERR_PARAM;

    zinf_batch_id_t target = 0u;
    bool should_notify = false;

    uint32_t key = lock_irq(log);
    if (log->pending_count > 0u) {
        /* Seal the currently open batch (if any) so later submissions start a
           new batch and cannot delay this flush. */
        zinf_pending_batch_t *tail = pending_at(log, (uint8_t)(log->pending_count - 1u));
        if (!tail->sealed) {
            tail->sealed       = 1u;
            log->open_batch_id = 0u;
        }
        target        = tail->id;
        should_notify = true;
    } else {
        target = 0u; /* Queue is empty — nothing pending to flush */
    }
    unlock_irq(log, key);

    if (out_batch_id) *out_batch_id = target;
    if (should_notify) notify_worker(log);
    return STORAGE_OK;
}

bool zinf_has_work(const zinf_logger_t *log) {
    if (!log) return false;
    uint32_t key = lock_irq(log);
    bool work = (log->fsm != ZINF_FSM_IDLE);
    if (!work && log->pending_count > 0u) {
        work = (pending_at_const(log, 0u)->sealed != 0u);
    }
    unlock_irq(log, key);
    return work;
}

uint8_t zinf_batch_status(const zinf_logger_t *log, zinf_batch_id_t batch_id,
                          zinf_batch_result_t *out) {
    if (!log || !out || batch_id == 0u) return STORAGE_ERR_PARAM;

    memset(out, 0, sizeof(*out));
    out->id    = batch_id;
    out->state = (uint8_t)ZINF_BATCH_UNKNOWN;

    uint32_t key = lock_irq(log);

    /* 1. Check active / pending FIFO */
    for (uint8_t i = 0u; i < log->pending_count; i++) {
        const zinf_pending_batch_t *b = pending_at_const(log, i);
        if (b->id == batch_id) {
            out->state  = (uint8_t)ZINF_BATCH_PENDING;
            out->status = STORAGE_OK;
            unlock_irq(log, key);
            return STORAGE_OK;
        }
    }

    /* 2. Check completion history */
    for (uint8_t i = 0u; i < log->history_count; i++) {
        uint8_t idx = (uint8_t)((log->history_head + i) % ZINF_BATCH_HISTORY_SIZE);
        if (log->history[idx].id == batch_id) {
            *out = log->history[idx];
            unlock_irq(log, key);
            return STORAGE_OK;
        }
    }

    unlock_irq(log, key);
    return STORAGE_OK;
}

uint8_t zinf_process(zinf_logger_t *log) {
    if (!log || !log->ctx) return STORAGE_ERR_PARAM;

    lock_io(log);

    if (log->fsm == ZINF_FSM_IDLE) {
        uint32_t key = lock_irq(log);
        if (log->pending_count == 0u || !log->pending[log->pending_head].sealed) {
            unlock_irq(log, key);
            unlock_io(log);
            return STORAGE_OK;
        }
        zinf_pending_batch_t head = log->pending[log->pending_head];
        size_t tail_pos = log->ring_tail;
        unlock_irq(log, key);

        log->active_id              = head.id;
        log->active_total_recs      = head.record_count;
        log->active_done_recs       = 0u;
        log->active_batch_bytes     = head.byte_len;
        log->active_ring_cursor     = tail_pos;
        log->active_sector_idx      = 0u;
        log->active_degraded        = 0u;
        log->active_next_seq_cursor = log->ctx->next_seq;

        size_t sectors_needed = count_sectors_for_active_batch(log);
        if (sectors_needed == 0u) {
            finish_active_batch(log, (uint8_t)ZINF_BATCH_COMMITTED, STORAGE_OK, 0u);
            unlock_io(log);
            return STORAGE_OK;
        }

        uint8_t brc = zinf_storage_plan_write(log->ctx, sectors_needed, &log->active_plan);
        if (brc != STORAGE_OK) {
            /* Medium full: preserve existing measurements, fail this batch with STORAGE_ERR_FULL */
            finish_active_batch(log, (uint8_t)ZINF_BATCH_FAILED, brc, 0u);
            unlock_io(log);
            return STORAGE_OK;
        }
        log->active_base_lba = log->active_plan.first_lba;

        if (pack_next_sector(log) == 0u) {
            finish_active_batch(log, (uint8_t)ZINF_BATCH_FAILED, STORAGE_ERR_PARAM, 0u);
            unlock_io(log);
            return STORAGE_OK;
        }
        log->fsm = log->active_plan.needs_retire ? ZINF_FSM_RETIRE_CKPT : ZINF_FSM_WRITE_MIRROR;
    }

    switch (log->fsm) {
    case ZINF_FSM_RETIRE_CKPT: {
        /* Barrier 0a (ring overwrite): publish retire checkpoint before touching old data LBAs */
        uint8_t crc = zinf_storage_write_checkpoint_ex(
            log->ctx, log->active_plan.retire_last, log->ctx->next_seq,
            log->active_plan.retire_flags, log->ctx->ring_wraps,
            log->active_plan.retire_tail,
            &log->pending_ckpt_slot, &log->pending_ckpt_gen);
        if (crc != STORAGE_OK) {
            finish_active_batch(log, (uint8_t)ZINF_BATCH_FAILED, crc, 0u);
            unlock_io(log);
            return STORAGE_OK;
        }
        log->fsm = ZINF_FSM_SYNC_RETIRE;
        break;
    }

    case ZINF_FSM_SYNC_RETIRE: {
        /* Barrier 0b: sync retire checkpoint so old LBAs are durably retired before overwrite */
        uint8_t src = zinf_storage_sync(log->ctx);
        if (src != STORAGE_OK) {
            finish_active_batch(log, (uint8_t)ZINF_BATCH_FAILED, src, 0u);
            unlock_io(log);
            return STORAGE_OK;
        }
        zinf_storage_finalize_checkpoint_ex(
            log->ctx, log->pending_ckpt_slot, log->pending_ckpt_gen,
            log->active_plan.retire_last, log->ctx->next_seq,
            log->active_plan.retire_flags, log->ctx->ring_wraps,
            log->active_plan.retire_tail);
        log->fsm = ZINF_FSM_WRITE_MIRROR;
        break;
    }

    case ZINF_FSM_WRITE_MIRROR: {
        uint64_t logical_lba = zinf_storage_plan_lba(
            log->ctx, &log->active_plan, (size_t)log->active_sector_idx);

        /* Skip blacklisted mirrors without wasting an I/O turn */
        while (log->active_mirror < log->ctx->mirror_count) {
            uint64_t phys = logical_lba + (uint64_t)log->active_mirror * log->ctx->mirror_offset;
            if (!zinf_is_bad_sector(log->ctx, phys)) break;
            log->active_degraded = 1u;
            log->active_mirror++;
        }

        if (log->active_mirror < log->ctx->mirror_count) {
            uint8_t wrc = zinf_storage_write_mirror(
                log->ctx, logical_lba, log->active_mirror,
                log->sector_buf, &log->active_sector_written, &log->active_degraded);
            if (wrc != STORAGE_OK) {
                finish_active_batch(log, (uint8_t)ZINF_BATCH_FAILED, wrc, 0u);
                unlock_io(log);
                return STORAGE_OK;
            }
            log->active_mirror++;
        }

        /* Skip any trailing blacklisted mirrors immediately */
        while (log->active_mirror < log->ctx->mirror_count) {
            uint64_t phys = logical_lba + (uint64_t)log->active_mirror * log->ctx->mirror_offset;
            if (!zinf_is_bad_sector(log->ctx, phys)) break;
            log->active_degraded = 1u;
            log->active_mirror++;
        }

        if (log->active_mirror >= log->ctx->mirror_count) {
            if (!log->active_sector_written) {
                finish_active_batch(log, (uint8_t)ZINF_BATCH_FAILED, STORAGE_ERR_DRIVER, 0u);
                unlock_io(log);
                return STORAGE_OK;
            }
            log->active_done_recs += log->active_sector_recs;
            log->active_sector_idx++;

            if (log->active_done_recs < log->active_total_recs) {
                if (pack_next_sector(log) == 0u) {
                    finish_active_batch(log, (uint8_t)ZINF_BATCH_FAILED, STORAGE_ERR_PARAM, 0u);
                    unlock_io(log);
                    return STORAGE_OK;
                }
            } else {
                log->fsm = ZINF_FSM_SYNC_DATA;
            }
        }
        break;
    }

    case ZINF_FSM_SYNC_DATA: {
        /* Barrier 1: synchronize all mirrored data sectors before publishing checkpoint */
        uint8_t src = zinf_storage_sync(log->ctx);
        if (src != STORAGE_OK) {
            finish_active_batch(log, (uint8_t)ZINF_BATCH_FAILED, src, 0u);
            unlock_io(log);
            return STORAGE_OK;
        }
        log->pending_new_last = log->active_plan.final_last;
        log->pending_new_seq  = log->ctx->next_seq + (uint64_t)log->active_done_recs;
        log->fsm = ZINF_FSM_WRITE_CKPT;
        break;
    }

    case ZINF_FSM_WRITE_CKPT: {
        uint8_t crc = zinf_storage_write_checkpoint_ex(
            log->ctx, log->pending_new_last, log->pending_new_seq,
            log->active_plan.final_flags, log->active_plan.final_wraps,
            log->active_plan.final_tail,
            &log->pending_ckpt_slot, &log->pending_ckpt_gen);
        if (crc != STORAGE_OK) {
            finish_active_batch(log, (uint8_t)ZINF_BATCH_FAILED, crc, 0u);
            unlock_io(log);
            return STORAGE_OK;
        }
        log->fsm = ZINF_FSM_SYNC_CKPT;
        break;
    }

    case ZINF_FSM_SYNC_CKPT: {
        /* Barrier 2: synchronize checkpoint before acknowledging durability */
        uint8_t src = zinf_storage_sync(log->ctx);
        if (src != STORAGE_OK) {
            finish_active_batch(log, (uint8_t)ZINF_BATCH_FAILED, src, 0u);
            unlock_io(log);
            return STORAGE_OK;
        }
        zinf_storage_finalize_checkpoint_ex(
            log->ctx, log->pending_ckpt_slot, log->pending_ckpt_gen,
            log->pending_new_last, log->pending_new_seq,
            log->active_plan.final_flags, log->active_plan.final_wraps,
            log->active_plan.final_tail);

        uint8_t term_status = log->active_degraded ? STORAGE_WARN_DEGRADED : STORAGE_OK;
        finish_active_batch(log, (uint8_t)ZINF_BATCH_COMMITTED, term_status, log->active_done_recs);
        break;
    }

    case ZINF_FSM_IDLE:
    default:
        break;
    }

    unlock_io(log);
    return STORAGE_OK;
}

uint8_t zinf_flush(zinf_logger_t *log) {
    if (!log) return STORAGE_ERR_PARAM;

    zinf_batch_id_t target = 0u;
    uint8_t rc = zinf_request_flush(log, &target);
    if (rc != STORAGE_OK) return rc;
    if (target == 0u) return STORAGE_OK;

    zinf_batch_result_t res;
    if (log->lock_ops.wait_batch) {
        log->lock_ops.wait_batch(log->lock_ops.lock_ctx, target);
        if (zinf_batch_status(log, target, &res) == STORAGE_OK &&
            res.state != (uint8_t)ZINF_BATCH_PENDING) {
            return res.status;
        }
    }

    for (;;) {
        if (zinf_batch_status(log, target, &res) != STORAGE_OK)
            return STORAGE_ERR_PARAM;
        if (res.state != (uint8_t)ZINF_BATCH_PENDING) {
            return (res.state == (uint8_t)ZINF_BATCH_UNKNOWN) ? STORAGE_OK : res.status;
        }
        zinf_process(log);
    }
}

uint8_t zinf_close(zinf_logger_t *log) {
    if (!log) return STORAGE_ERR_PARAM;

    uint32_t key = lock_irq(log);
    log->closing = 1u;
    unlock_irq(log, key);

    uint8_t rc = zinf_flush(log);

    key = lock_irq(log);
    log->closed = 1u;
    unlock_irq(log, key);

    return rc;
}

uint8_t zinf_logger_reopen(zinf_logger_t *log, zinf_ctx_t *ctx) {
    if (!log || !ctx || !ctx->driver) return STORAGE_ERR_PARAM;
    if (!ctx->is_open) return STORAGE_ERR_NOT_OPEN;
    if (ctx->format_version != META_FORMAT_VER) return STORAGE_ERR_UNSUPPORTED_VERSION;

    lock_io(log);
    uint32_t key = lock_irq(log);
    if (!log->closed && (log->pending_count > 0u || log->fsm != ZINF_FSM_IDLE)) {
        unlock_irq(log, key);
        unlock_io(log);
        return STORAGE_ERR_PARAM;
    }
    log->ctx           = ctx;
    log->ring_head     = 0u;
    log->ring_tail     = 0u;
    log->ring_used     = 0u;
    log->pending_head  = 0u;
    log->pending_count = 0u;
    log->open_batch_id = 0u;
    log->closing       = 0u;
    log->closed        = 0u;
    log->fsm           = ZINF_FSM_IDLE;
    log->active_id     = 0u;
    unlock_irq(log, key);
    unlock_io(log);
    return STORAGE_OK;
}

/* -----------------------------------------------------------------------
   Card hot-swap / re-mount monitor
   ----------------------------------------------------------------------- */

uint8_t zinf_media_monitor_init(zinf_media_monitor_t *mon, zinf_ctx_t *ctx,
                                zinf_logger_t *logger,
                                bool (*card_present)(void *user_ctx),
                                void *user_ctx,
                                bool auto_format_if_blank,
                                uint16_t format_flags) {
    if (!mon || !ctx || !card_present) return STORAGE_ERR_PARAM;
    memset(mon, 0, sizeof(*mon));
    mon->ctx                  = ctx;
    mon->logger               = logger;
    mon->card_present         = card_present;
    mon->user_ctx             = user_ctx;
    mon->auto_format_if_blank = auto_format_if_blank;
    mon->format_flags         = format_flags;
    mon->was_present          = card_present(user_ctx);
    mon->last_status          = STORAGE_OK;
    return STORAGE_OK;
}

zinf_media_event_t zinf_media_poll(zinf_media_monitor_t *mon) {
    if (!mon || !mon->ctx || !mon->card_present) return ZINF_MEDIA_UNCHANGED;

    bool present = mon->card_present(mon->user_ctx);
    if (present == mon->was_present) {
        return ZINF_MEDIA_UNCHANGED;
    }

    mon->was_present = present;

    if (!present) {
        if (mon->logger && !mon->logger->closed) {
            (void)zinf_close(mon->logger);
        }
        mon->last_status = zinf_close_ctx(mon->ctx);
        return ZINF_MEDIA_REMOVED;
    }

    uint8_t rc = zinf_remount(mon->ctx, mon->auto_format_if_blank, mon->format_flags);
    if (rc == STORAGE_OK && mon->logger) {
        rc = zinf_logger_reopen(mon->logger, mon->ctx);
    }
    mon->last_status = rc;
    return (rc == STORAGE_OK) ? ZINF_MEDIA_INSERTED : ZINF_MEDIA_INSERT_ERR;
}
