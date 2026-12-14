#define _POSIX_C_SOURCE 200809L
#include "framework.h"
#include "zinf.h"
#include "storage.h"
#include "ram_driver.h"
#include "sd_driver.h"
#include "helper.h"

#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>

/* -----------------------------------------------------------------------
   Helpers
   ----------------------------------------------------------------------- */

static void setup_ram_ctx(zinf_ctx_t *ctx, uint64_t sectors, uint8_t mirrors, uint8_t meta_sects) {
    ram_driver_set_capacity(sectors);
    ram_driver_set_cache_mode(0);
    ram_driver_reset_faults();
    ASSERT_EQ(ram_driver.init(&ram_driver), DRIVER_OK);

    memset(ctx, 0, sizeof(*ctx));
    ctx->driver           = &ram_driver;
    ctx->sector_size      = SECTOR_SIZE;
    ctx->mirror_count     = mirrors;
    ctx->metadata_sectors = meta_sects;
    ctx->mirror_offset    = (sectors - meta_sects) / mirrors;
    ctx->raid_offset      = ctx->mirror_offset;
    ctx->log_sector       = 0u;
}

static uint32_t read_u32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t read_u64_le(const uint8_t *p) {
    return (uint64_t)p[0] | ((uint64_t)p[1] << 8) | ((uint64_t)p[2] << 16) | ((uint64_t)p[3] << 24)
         | ((uint64_t)p[4] << 32) | ((uint64_t)p[5] << 40) | ((uint64_t)p[6] << 48) | ((uint64_t)p[7] << 56);
}

/* -----------------------------------------------------------------------
   1. Non-destructive open vs explicit format (non-ZINF, damaged v5, legacy v4)
   ----------------------------------------------------------------------- */

static void test_v5_non_destructive_open_and_format(void) {
    TEST_BEGIN("v5_non_destructive_open_and_format");

    zinf_ctx_t ctx;
    setup_ram_ctx(&ctx, 256u, 3u, 4u);

    size_t raw_len = 0;
    const uint8_t *raw = ram_driver_raw_data(&raw_len);
    uint8_t *snapshot = (uint8_t *)malloc(raw_len);
    ASSERT_NE(snapshot, NULL);

    /* (a) Pre-populated non-ZINF image: open fails and leaves every byte untouched */
    uint8_t *pattern = (uint8_t *)malloc(raw_len);
    ASSERT_NE(pattern, NULL);
    for (size_t i = 0; i < raw_len; i++) pattern[i] = (uint8_t)((i * 37u + 0xA5u) & 0xFFu);
    pattern[510] = 0x55u;
    pattern[511] = 0xAAu; /* FAT/MBR signature */
    ram_driver_load_raw(pattern, raw_len);
    memcpy(snapshot, raw, raw_len);

    ASSERT_EQ(zinf_open(&ctx), STORAGE_ERR_INVALID_FORMAT);
    ASSERT_EQ(memcmp(raw, snapshot, raw_len), 0);
    ASSERT_EQ(zinf_open_readonly(&ctx), STORAGE_ERR_INVALID_FORMAT);
    ASSERT_EQ(memcmp(raw, snapshot, raw_len), 0);

    /* (b) Damaged ZINF v5 image (both checkpoints corrupted): open fails, untouched */
    ASSERT_EQ(zinf_format(&ctx), STORAGE_OK);
    ram_driver_corrupt(0u, 16u, 0xFFu); /* Break Checkpoint A CRC */
    ram_driver_corrupt(1u, 16u, 0xFFu); /* Checkpoint B is uninitialized */
    memcpy(snapshot, raw, raw_len);

    zinf_ctx_t ctx2;
    memset(&ctx2, 0, sizeof(ctx2));
    ctx2.driver = &ram_driver;
    ASSERT_EQ(zinf_open(&ctx2), STORAGE_ERR_CORRUPT);
    ASSERT_EQ(memcmp(raw, snapshot, raw_len), 0);

    /* (c) Legacy Format v4 image: embedded zinf_open rejects without modifying bytes,
           while zinf_open_readonly (Studio) opens it cleanly as v4. */
    uint8_t v4_sec[SECTOR_SIZE];
    memset(v4_sec, 0, sizeof(v4_sec));
    v4_sec[0] = META_MAGIC_B0;
    v4_sec[1] = META_MAGIC_B1;
    v4_sec[2] = META_MAGIC_B2;
    v4_sec[3] = META_MAGIC_B3;
    v4_sec[4] = (uint8_t)META_FORMAT_VER_V4;
    v4_sec[5] = 0u;
    v4_sec[8] = 5u; /* last_sector = 5 */
    v4_sec[16] = 1u; /* version = 1 */
    ram_driver_drop_buffer();
    ASSERT_EQ(write_sector(&ctx, 0u, v4_sec), DRIVER_OK);
    memcpy(snapshot, raw, raw_len);

    memset(&ctx2, 0, sizeof(ctx2));
    ctx2.driver = &ram_driver;
    ASSERT_EQ(zinf_open(&ctx2), STORAGE_ERR_UNSUPPORTED_VERSION);
    ASSERT_EQ(memcmp(raw, snapshot, raw_len), 0);

    ASSERT_EQ(zinf_open_readonly(&ctx2), STORAGE_OK);
    ASSERT_EQ(ctx2.format_version, META_FORMAT_VER_V4);
    ASSERT_EQ(ctx2.last_sector, 5u);
    ASSERT_EQ(memcmp(raw, snapshot, raw_len), 0);

    /* (d) Explicit format allows subsequent open & monotonic boot sessions */
    ctx2.mirror_count     = 3u;
    ctx2.metadata_sectors = 4u;
    ctx2.mirror_offset    = 0u; /* Auto-compute from total_sectors */
    ASSERT_EQ(zinf_format(&ctx2), STORAGE_OK);
    ASSERT_EQ(ctx2.mirror_offset, (256u - 4u) / 3u);

    zinf_ctx_t ctx3;
    memset(&ctx3, 0, sizeof(ctx3));
    ctx3.driver = &ram_driver;
    ASSERT_EQ(zinf_open(&ctx3), STORAGE_OK);
    ASSERT_EQ(ctx3.format_version, META_FORMAT_VER);
    ASSERT_EQ(ctx3.boot_session, 1u);
    ASSERT_EQ(ctx3.metadata_sectors, 4u);
    ASSERT_EQ(ctx3.mirror_count, 3u);
    ASSERT_EQ(ctx3.mirror_offset, (256u - 4u) / 3u);

    free(pattern);
    free(snapshot);
    ram_driver.deinit(&ram_driver);
    TEST_END("v5_non_destructive_open_and_format");
}

/* -----------------------------------------------------------------------
   2. Alternating checkpoints + CRC/out-of-range recovery
   ----------------------------------------------------------------------- */

static void test_v5_alternating_checkpoints_and_range_validation(void) {
    TEST_BEGIN("v5_alternating_checkpoints_and_range_validation");

    zinf_ctx_t ctx;
    setup_ram_ctx(&ctx, 256u, 3u, 4u);
    ASSERT_EQ(zinf_format(&ctx), STORAGE_OK);
    ASSERT_EQ(zinf_open(&ctx), STORAGE_OK);

    /* Commit 3 records -> checkpoints alternate: slot 0 (gen 1), slot 1 (gen 2), slot 0 (gen 3), slot 1 (gen 4) */
    uint8_t payload[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    ASSERT_EQ(zinf_write_record(&ctx, 1u, payload, sizeof(payload), NULL), STORAGE_OK);
    ASSERT_EQ(ctx.active_ckpt_slot, 1u);
    ASSERT_EQ(ctx.generation, 2u);
    ASSERT_EQ(ctx.last_sector, 4u);

    ASSERT_EQ(zinf_write_record(&ctx, 1u, payload, sizeof(payload), NULL), STORAGE_OK);
    ASSERT_EQ(ctx.active_ckpt_slot, 0u);
    ASSERT_EQ(ctx.generation, 3u);
    ASSERT_EQ(ctx.last_sector, 5u);

    /* Corrupt newest checkpoint (slot 0, gen 3) -> open falls back to slot 1 (gen 2, last=4) */
    ram_driver_corrupt(0u, 20u, 0x99u);
    zinf_ctx_t reopened;
    memset(&reopened, 0, sizeof(reopened));
    reopened.driver = &ram_driver;
    ASSERT_EQ(zinf_open(&reopened), STORAGE_OK);
    ASSERT_EQ(reopened.active_ckpt_slot, 1u);
    ASSERT_EQ(reopened.generation, 2u);
    ASSERT_EQ(reopened.last_sector, 4u);

    /* Craft a higher-generation checkpoint in slot 0 with a VALID CRC but out-of-range cursor! */
    uint8_t bad_ck[SECTOR_SIZE];
    ASSERT_EQ(read_sector(&reopened, 1u, bad_ck), DRIVER_OK);
    /* Set generation = 99, last_sector = 999999 (way past device capacity) */
    bad_ck[ZINF_CKPT_OFF_GENERATION] = 99u;
    bad_ck[ZINF_CKPT_OFF_LAST_SECT]  = 0xFFu;
    bad_ck[ZINF_CKPT_OFF_LAST_SECT + 1] = 0xFFu;
    bad_ck[ZINF_CKPT_OFF_LAST_SECT + 2] = 0x0Fu;
    uint32_t crc = zinf_crc32(bad_ck, SECTOR_SIZE - 4u);
    bad_ck[SECTOR_SIZE - 4u] = (uint8_t)(crc & 0xFFu);
    bad_ck[SECTOR_SIZE - 3u] = (uint8_t)((crc >> 8) & 0xFFu);
    bad_ck[SECTOR_SIZE - 2u] = (uint8_t)((crc >> 16) & 0xFFu);
    bad_ck[SECTOR_SIZE - 1u] = (uint8_t)((crc >> 24) & 0xFFu);
    ASSERT_EQ(write_sector(&reopened, 0u, bad_ck), DRIVER_OK);

    /* Open must reject the out-of-range slot 0 and select valid slot 1 (gen 2) */
    memset(&reopened, 0, sizeof(reopened));
    reopened.driver = &ram_driver;
    ASSERT_EQ(zinf_open(&reopened), STORAGE_OK);
    ASSERT_EQ(reopened.active_ckpt_slot, 1u);
    ASSERT_EQ(reopened.generation, 2u);
    ASSERT_EQ(reopened.last_sector, 4u);

    ram_driver.deinit(&ram_driver);
    TEST_END("v5_alternating_checkpoints_and_range_validation");
}

/* -----------------------------------------------------------------------
   3. Exhaustive power-loss interruption matrix (data writes, Barrier 1,
      checkpoint write with torn bytes, Barrier 2 before & after flush)
   ----------------------------------------------------------------------- */

static void verify_record_in_sector(zinf_ctx_t *ctx, uint64_t lba, uint32_t expected_magic) {
    uint8_t payload[PAYLOAD_SIZE];
    uint8_t hdr = 0u;
    ASSERT_EQ(raid_read_with_header(ctx, lba, payload, &hdr), STORAGE_OK);
    ASSERT_EQ(hdr, ZINF_HDR_TYPED_RECORDS);
    uint16_t count = (uint16_t)payload[12] | ((uint16_t)payload[13] << 8);
    ASSERT_NE(count, 0u);
    /* First record starts at payload[16]: [0]=type, [1]=flags, [2..3]=len, [4..]=wire (no ts) */
    uint32_t got = read_u32_le(payload + 16u + 4u);
    ASSERT_EQ(got, expected_magic);
}

static void run_single_interruption_case(int fail_kind, uint32_t fail_at, uint32_t torn_or_after) {
    zinf_ctx_t ctx;
    setup_ram_ctx(&ctx, 256u, 3u, 4u);
    ram_driver_set_cache_mode(1);
    ASSERT_EQ(zinf_format(&ctx), STORAGE_OK);
    ASSERT_EQ(zinf_open(&ctx), STORAGE_OK);

    static uint8_t ws[4096];
    zinf_logger_t logger;
    zinf_logger_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.ctx            = &ctx;
    cfg.workspace      = ws;
    cfg.workspace_size = sizeof(ws);
    ASSERT_EQ(zinf_logger_init(&logger, &cfg), STORAGE_OK);

    /* Batch 1: commit durably before fault injection */
    uint8_t b1[4] = { 0x11, 0x22, 0x33, 0x44 };
    ASSERT_EQ(zinf_submit(&logger, 1u, b1, sizeof(b1), NULL, NULL), STORAGE_OK);
    ASSERT_EQ(zinf_flush(&logger), STORAGE_OK);
    uint64_t committed_last = ctx.last_sector;
    uint64_t committed_seq  = ctx.next_seq;
    ASSERT_EQ(committed_seq, 1u);

    /* Arm power-loss interruption for Batch 2 (2 sectors = 6 mirror writes + sync1 + ckpt write + sync2) */
    ram_driver_reset_faults();
    if (fail_kind == 0) {
        ram_driver_fail_on_write(fail_at, torn_or_after);
    } else {
        ram_driver_fail_on_sync(fail_at, (int)torn_or_after);
    }

    /* Queue enough records to span 2 sectors in Batch 2 */
    uint8_t b2[40];
    memset(b2, 0xB2, sizeof(b2));
    b2[0] = 0xAA; b2[1] = 0xBB; b2[2] = 0xCC; b2[3] = 0xDD;
    for (int i = 0; i < 12; i++) {
        ASSERT_EQ(zinf_submit(&logger, 1u, b2, sizeof(b2), NULL, NULL), STORAGE_OK);
    }
    uint8_t flush_rc = zinf_flush(&logger);
    ASSERT_EQ(flush_rc, STORAGE_ERR_DRIVER);

    /* Cut power: discard unsynced RAM/cache state */
    ram_driver_power_loss();

    /* Reboot & recover via zinf_open */
    zinf_ctx_t boot2;
    memset(&boot2, 0, sizeof(boot2));
    boot2.driver = &ram_driver;
    ASSERT_EQ(zinf_open(&boot2), STORAGE_OK);

    /* Batch 1 MUST survive intact */
    verify_record_in_sector(&boot2, 4u, 0x44332211u);

    /* Batch 2 MUST be either completely absent OR completely present (all 12 records!) */
    bool absent  = (boot2.next_seq == committed_seq && boot2.last_sector == committed_last);
    bool present = (boot2.next_seq == committed_seq + 12u && boot2.last_sector > committed_last);
    ASSERT_EQ((absent || present), true);

    if (present) {
        for (uint64_t s = committed_last + 1u; s <= boot2.last_sector; s++) {
            verify_record_in_sector(&boot2, s, 0xDDCCBBAAu);
        }
    }

    /* Appending Batch 3 after recovery MUST succeed cleanly */
    zinf_logger_t logger2;
    cfg.ctx = &boot2;
    ASSERT_EQ(zinf_logger_init(&logger2, &cfg), STORAGE_OK);
    uint8_t b3[4] = { 0x77, 0x88, 0x99, 0xEE };
    ASSERT_EQ(zinf_submit(&logger2, 1u, b3, sizeof(b3), NULL, NULL), STORAGE_OK);
    ASSERT_EQ(zinf_close(&logger2), STORAGE_OK);
    verify_record_in_sector(&boot2, boot2.last_sector, 0xEE998877u);

    ram_driver.deinit(&ram_driver);
}

static void test_power_loss_interruption_matrix(void) {
    TEST_BEGIN("power_loss_interruption_matrix");

    /* 1. Interruption on EVERY mirror data write (writes 1..6) with 0 and partial torn bytes */
    for (uint32_t w = 1u; w <= 6u; w++) {
        run_single_interruption_case(0, w, 0u);
        run_single_interruption_case(0, w, 137u);
    }
    /* 2. Interruption during Barrier 1 (sync 1 after data writes) before and after flush */
    run_single_interruption_case(1, 1u, 0u);
    run_single_interruption_case(1, 1u, 1u);
    /* 3. Interruption during Checkpoint write (write 7) with various torn prefix lengths */
    run_single_interruption_case(0, 7u, 0u);
    run_single_interruption_case(0, 7u, 8u);
    run_single_interruption_case(0, 7u, 64u);
    run_single_interruption_case(0, 7u, 509u);
    /* 4. Interruption during Barrier 2 (sync 2 after checkpoint write): before & after flush */
    run_single_interruption_case(1, 2u, 0u); /* Absent */
    run_single_interruption_case(1, 2u, 1u); /* Present in full */

    TEST_END("power_loss_interruption_matrix");
}

/* -----------------------------------------------------------------------
   4. Async queue saturation, separate RAM vs durable acks, flush isolation,
      incremental zinf_process() (1 I/O per step), and storage-full behavior
   ----------------------------------------------------------------------- */

typedef struct {
    uint32_t count;
    zinf_batch_result_t last[8];
} cb_tracker_t;

static void track_complete(const zinf_batch_result_t *res, void *user) {
    cb_tracker_t *t = (cb_tracker_t *)user;
    if (t->count < 8u) t->last[t->count] = *res;
    t->count++;
}

static void test_async_queue_flush_isolation_and_full(void) {
    TEST_BEGIN("async_queue_flush_isolation_and_full");

    zinf_ctx_t ctx;
    setup_ram_ctx(&ctx, 128u, 3u, 4u);
    ASSERT_EQ(zinf_format(&ctx), STORAGE_OK);
    ASSERT_EQ(zinf_open(&ctx), STORAGE_OK);

    /* Tiny workspace: fits a few records, then rejects with STORAGE_ERR_QUEUE_FULL */
    uint8_t small_ws[128];
    cb_tracker_t cb;
    memset(&cb, 0, sizeof(cb));

    zinf_logger_t logger;
    zinf_logger_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.ctx            = &ctx;
    cfg.workspace      = small_ws;
    cfg.workspace_size = sizeof(small_ws);
    cfg.on_complete    = track_complete;
    cfg.complete_ctx   = &cb;
    ASSERT_EQ(zinf_logger_init(&logger, &cfg), STORAGE_OK);

    uint8_t rec[16];
    memset(rec, 0x3C, sizeof(rec));
    zinf_batch_id_t b1 = 0u;
    uint32_t accepted = 0u;
    while (true) {
        rec[0] = (uint8_t)(accepted + 1u);
        uint8_t rc = zinf_submit(&logger, 1u, rec, sizeof(rec), NULL, &b1);
        if (rc == STORAGE_ERR_QUEUE_FULL) break;
        ASSERT_EQ(rc, STORAGE_OK);
        accepted++;
    }
    ASSERT_NE(accepted, 0u);
    ASSERT_EQ(cb.count, 0u); /* RAM accepted, NOT durable yet! */

    zinf_batch_result_t st;
    ASSERT_EQ(zinf_batch_status(&logger, b1, &st), STORAGE_OK);
    ASSERT_EQ(st.state, (uint8_t)ZINF_BATCH_PENDING);

    /* Seal Batch 1 with zinf_request_flush */
    zinf_batch_id_t flush_id = 0u;
    ASSERT_EQ(zinf_request_flush(&logger, &flush_id), STORAGE_OK);
    ASSERT_EQ(flush_id, b1);

    /* Step zinf_process() incrementally — verify each call executes at most 1 write or sync! */
    uint32_t steps = 0u;
    while (zinf_has_work(&logger)) {
        uint32_t w0 = ram_driver_write_count();
        uint32_t s0 = ram_driver_sync_count();
        ASSERT_EQ(zinf_process(&logger), STORAGE_OK);
        uint32_t dw = ram_driver_write_count() - w0;
        uint32_t ds = ram_driver_sync_count() - s0;
        ASSERT_EQ((dw + ds <= 1u), true);
        steps++;
    }
    /* 1 sector * 3 mirrors (3 writes) + Barrier 1 (1 sync) + checkpoint (1 write) + Barrier 2 (1 sync) = 6 steps */
    ASSERT_EQ(steps, 6u);
    ASSERT_EQ(cb.count, 1u);
    ASSERT_EQ(cb.last[0].id, flush_id);
    ASSERT_EQ(cb.last[0].state, (uint8_t)ZINF_BATCH_COMMITTED);
    ASSERT_EQ(cb.last[0].status, STORAGE_OK);
    ASSERT_EQ(cb.last[0].records_committed, accepted);

    /* Flush isolation: submit to Batch A, call zinf_request_flush, submit to Batch B,
       verify Batch A completes BEFORE Batch B! */
    zinf_batch_id_t id_a = 0u, id_b = 0u, req_a = 0u;
    ASSERT_EQ(zinf_submit(&logger, 1u, rec, sizeof(rec), NULL, &id_a), STORAGE_OK);
    ASSERT_EQ(zinf_request_flush(&logger, &req_a), STORAGE_OK);
    ASSERT_EQ(req_a, id_a);
    ASSERT_EQ(zinf_submit(&logger, 2u, rec, sizeof(rec), NULL, &id_b), STORAGE_OK);
    ASSERT_NE(id_a, id_b);

    /* Process until id_a completes — id_b is still unsealed / pending, never delayed id_a! */
    while (true) {
        ASSERT_EQ(zinf_batch_status(&logger, id_a, &st), STORAGE_OK);
        if (st.state != (uint8_t)ZINF_BATCH_PENDING) break;
        ASSERT_EQ(zinf_process(&logger), STORAGE_OK);
    }
    ASSERT_EQ(st.state, (uint8_t)ZINF_BATCH_COMMITTED);
    ASSERT_EQ(st.records_committed, 1u);
    ASSERT_EQ(zinf_batch_status(&logger, id_b, &st), STORAGE_OK);
    ASSERT_EQ(st.state, (uint8_t)ZINF_BATCH_PENDING);

    /* Close drains id_b and rejects subsequent submissions with STORAGE_ERR_CLOSED */
    ASSERT_EQ(zinf_close(&logger), STORAGE_OK);
    ASSERT_EQ(zinf_batch_status(&logger, id_b, &st), STORAGE_OK);
    ASSERT_EQ(st.state, (uint8_t)ZINF_BATCH_COMMITTED);
    ASSERT_EQ(zinf_submit(&logger, 1u, rec, sizeof(rec), NULL, NULL), STORAGE_ERR_CLOSED);

    ram_driver.deinit(&ram_driver);

    /* Storage full test: small 10-sector image (4 metadata + 3*2 data sectors = 2 logical data sectors) */
    setup_ram_ctx(&ctx, 10u, 3u, 4u);
    ASSERT_EQ(zinf_format(&ctx), STORAGE_OK);
    ASSERT_EQ(zinf_open(&ctx), STORAGE_OK);
    memset(&cb, 0, sizeof(cb));
    cfg.ctx = &ctx;
    ASSERT_EQ(zinf_logger_init(&logger, &cfg), STORAGE_OK);

    /* Fill both available logical sectors (sectors 4 and 5) */
    for (int s = 0; s < 2; s++) {
        uint8_t v[4] = { (uint8_t)(s + 10), 0xAA, 0xBB, 0xCC };
        ASSERT_EQ(zinf_submit(&logger, 1u, v, sizeof(v), NULL, NULL), STORAGE_OK);
        ASSERT_EQ(zinf_flush(&logger), STORAGE_OK);
    }

    /* 3rd batch accepts into RAM (STORAGE_OK), then completes with STORAGE_ERR_FULL */
    zinf_batch_id_t full_id = 0u;
    uint8_t v3[4] = { 0x99, 0x99, 0x99, 0x99 };
    ASSERT_EQ(zinf_submit(&logger, 1u, v3, sizeof(v3), NULL, &full_id), STORAGE_OK);
    ASSERT_EQ(zinf_flush(&logger), STORAGE_ERR_FULL);
    ASSERT_EQ(zinf_batch_status(&logger, full_id, &st), STORAGE_OK);
    ASSERT_EQ(st.state, (uint8_t)ZINF_BATCH_FAILED);
    ASSERT_EQ(st.status, STORAGE_ERR_FULL);
    ASSERT_EQ(st.records_committed, 0u);

    /* Existing data in sectors 4 and 5 MUST remain 100% intact */
    verify_record_in_sector(&ctx, 4u, 0xCCBBAA0Au);
    verify_record_in_sector(&ctx, 5u, 0xCCBBAA0Bu);

    ram_driver.deinit(&ram_driver);
    TEST_END("async_queue_flush_isolation_and_full");
}

/* -----------------------------------------------------------------------
   5. SD SPI driver CSD capacity (CMD9) + sync (CMD13) + shared SPI bus lock
   ----------------------------------------------------------------------- */

typedef struct {
    uint8_t  storage[2048 * 512]; /* 1 MiB = 2048 sectors */
    int      sd_cs_active;
    int      sensor_cs_active;
    int      bus_locked;
    uint32_t lock_count;
    uint32_t unlock_count;
    uint32_t overlap_violations;
    uint32_t trailing_ff_missing;
    uint8_t  last_tx_after_cs_high;
    int      saw_clock_after_cs_high;

    /* Simple SPI SD state machine */
    uint8_t  cmd_buf[6];
    int      cmd_pos;
    uint8_t  tx_fifo[600];
    size_t   tx_len;
    size_t   tx_pos;
    int      receiving_write;
    uint32_t write_lba;
    int      write_stage; /* 0=wait 0xFE, 1=512 data, 2=2 CRC */
    size_t   write_idx;
} mock_spi_bus_t;

static void mock_bus_lock(spi_handle_t h) {
    mock_spi_bus_t *b = (mock_spi_bus_t *)h;
    if (b->bus_locked) b->overlap_violations++;
    b->bus_locked = 1;
    b->lock_count++;
}

static void mock_bus_unlock(spi_handle_t h) {
    mock_spi_bus_t *b = (mock_spi_bus_t *)h;
    if (b->sd_cs_active || b->sensor_cs_active) b->overlap_violations++;
    if (!b->saw_clock_after_cs_high) b->trailing_ff_missing++;
    b->bus_locked = 0;
    b->unlock_count++;
}

static void mock_sd_cs_set(spi_handle_t h, int active) {
    mock_spi_bus_t *b = (mock_spi_bus_t *)h;
    if (active && b->sensor_cs_active) b->overlap_violations++;
    if (!active && b->sd_cs_active) {
        b->saw_clock_after_cs_high = 0;
    }
    b->sd_cs_active = active;
    if (!active) {
        b->cmd_pos = 0;
        b->tx_len  = 0;
        b->tx_pos  = 0;
        b->receiving_write = 0;
    }
}

static void mock_sd_handle_cmd(mock_spi_bus_t *b) {
    uint8_t  cmd = b->cmd_buf[0] & 0x3Fu;
    uint32_t arg = ((uint32_t)b->cmd_buf[1] << 24)
                 | ((uint32_t)b->cmd_buf[2] << 16)
                 | ((uint32_t)b->cmd_buf[3] << 8)
                 | ((uint32_t)b->cmd_buf[4]);
    b->tx_pos = 0;
    b->tx_len = 0;

    if (cmd == 0u) { /* CMD0 -> R1 IDLE */
        b->tx_fifo[b->tx_len++] = 0x01u;
    } else if (cmd == 8u) { /* CMD8 -> R7 */
        b->tx_fifo[b->tx_len++] = 0x01u;
        b->tx_fifo[b->tx_len++] = 0x00u;
        b->tx_fifo[b->tx_len++] = 0x00u;
        b->tx_fifo[b->tx_len++] = 0x01u;
        b->tx_fifo[b->tx_len++] = 0xAAu;
    } else if (cmd == 55u) {
        b->tx_fifo[b->tx_len++] = 0x01u;
    } else if (cmd == 41u) {
        b->tx_fifo[b->tx_len++] = 0x00u; /* Ready */
    } else if (cmd == 58u) { /* OCR: CCS=1 (SDHC) */
        b->tx_fifo[b->tx_len++] = 0x00u;
        b->tx_fifo[b->tx_len++] = 0xC0u;
        b->tx_fifo[b->tx_len++] = 0xFFu;
        b->tx_fifo[b->tx_len++] = 0x80u;
        b->tx_fifo[b->tx_len++] = 0x00u;
    } else if (cmd == 9u) { /* CSD v2.0 for 2048 sectors: (C_SIZE + 1) * 1024 = 2048 => C_SIZE = 1 */
        b->tx_fifo[b->tx_len++] = 0x00u;
        b->tx_fifo[b->tx_len++] = 0xFEu;
        uint8_t csd[16];
        memset(csd, 0, sizeof(csd));
        csd[0] = 0x40u; /* CSD structure = 1 (v2.0) */
        csd[9] = 1u;    /* C_SIZE = 1 -> 2 * 1024 = 2048 sectors */
        memcpy(b->tx_fifo + b->tx_len, csd, 16u);
        b->tx_len += 16u;
        b->tx_fifo[b->tx_len++] = 0xFFu;
        b->tx_fifo[b->tx_len++] = 0xFFu;
    } else if (cmd == 13u) { /* CMD13 SEND_STATUS -> R2 = 0x00, 0x00 */
        b->tx_fifo[b->tx_len++] = 0x00u;
        b->tx_fifo[b->tx_len++] = 0x00u;
    } else if (cmd == 17u) { /* READ_SINGLE_BLOCK */
        b->tx_fifo[b->tx_len++] = 0x00u;
        b->tx_fifo[b->tx_len++] = 0xFEu;
        memcpy(b->tx_fifo + b->tx_len, b->storage + (size_t)arg * 512u, 512u);
        b->tx_len += 512u;
        b->tx_fifo[b->tx_len++] = 0xFFu;
        b->tx_fifo[b->tx_len++] = 0xFFu;
    } else if (cmd == 24u) { /* WRITE_BLOCK */
        b->tx_fifo[b->tx_len++] = 0x00u;
        b->receiving_write = 1;
        b->write_lba       = arg;
        b->write_stage     = 0;
        b->write_idx       = 0;
    } else {
        b->tx_fifo[b->tx_len++] = 0x04u;
    }
}

static uint8_t mock_sd_xfer(spi_handle_t h, uint8_t tx) {
    mock_spi_bus_t *b = (mock_spi_bus_t *)h;
    if (!b->sd_cs_active) {
        b->last_tx_after_cs_high   = tx;
        b->saw_clock_after_cs_high = 1;
        return 0xFFu;
    }
    if (b->tx_pos < b->tx_len) {
        return b->tx_fifo[b->tx_pos++];
    }
    if (b->receiving_write) {
        if (b->write_stage == 0) {
            if (tx == 0xFEu) { b->write_stage = 1; b->write_idx = 0; }
            return 0xFFu;
        } else if (b->write_stage == 1) {
            b->storage[(size_t)b->write_lba * 512u + b->write_idx++] = tx;
            if (b->write_idx >= 512u) { b->write_stage = 2; b->write_idx = 0; }
            return 0xFFu;
        } else {
            b->write_idx++;
            if (b->write_idx >= 2u) {
                b->receiving_write = 0;
                b->tx_pos = 0;
                b->tx_len = 1;
                b->tx_fifo[0] = 0x05u; /* Data accepted */
            }
            return 0xFFu;
        }
    }
    if (b->cmd_pos == 0) {
        if ((tx & 0xC0u) == 0x40u) {
            b->cmd_buf[b->cmd_pos++] = tx;
        }
        return 0xFFu;
    }
    b->cmd_buf[b->cmd_pos++] = tx;
    if (b->cmd_pos == 6) {
        b->cmd_pos = 0;
        mock_sd_handle_cmd(b);
    }
    return 0xFFu;
}

static void test_sd_driver_csd_and_shared_spi_bus(void) {
    TEST_BEGIN("sd_driver_csd_and_shared_spi_bus");

    mock_spi_bus_t *bus = (mock_spi_bus_t *)calloc(1u, sizeof(mock_spi_bus_t));
    ASSERT_NE(bus, NULL);

    sd_spi_ops_t ops;
    memset(&ops, 0, sizeof(ops));
    ops.cs_set     = mock_sd_cs_set;
    ops.xfer       = mock_sd_xfer;
    ops.bus_lock   = mock_bus_lock;
    ops.bus_unlock = mock_bus_unlock;

    sd_driver_init_spi(bus, &ops);
    ASSERT_EQ(sd_driver.init(&sd_driver), DRIVER_OK);
    ASSERT_EQ(sd_driver.total_sectors, 2048u);
    ASSERT_EQ(sd_driver.total_size_bytes, 2048u * 512u);

    /* Format & write via ZINF while interleaving shared-bus sensor transactions */
    zinf_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.driver = &sd_driver;
    ASSERT_EQ(zinf_format(&ctx), STORAGE_OK);
    ASSERT_EQ(zinf_open(&ctx), STORAGE_OK);

    /* Simulate shared SPI sensor transfer between SD operations */
    mock_bus_lock(bus);
    bus->sensor_cs_active = 1;
    bus->sensor_cs_active = 0;
    bus->saw_clock_after_cs_high = 1;
    mock_bus_unlock(bus);

    uint8_t sample[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    ASSERT_EQ(zinf_write_record(&ctx, 1u, sample, sizeof(sample), NULL), STORAGE_OK);
    ASSERT_EQ(sd_driver.sync(&sd_driver), DRIVER_OK);

    ASSERT_EQ(bus->overlap_violations, 0u);
    ASSERT_EQ(bus->trailing_ff_missing, 0u);
    ASSERT_EQ(bus->lock_count, bus->unlock_count);

    sd_driver.deinit(&sd_driver);
    free(bus);
    TEST_END("sd_driver_csd_and_shared_spi_bus");
}

/* -----------------------------------------------------------------------
   6. Multi-threaded producer + worker test (pthreads mirroring Zephyr model)
   ----------------------------------------------------------------------- */

typedef struct {
    pthread_mutex_t irq_mtx;
    pthread_mutex_t io_mtx;
    pthread_mutex_t wait_mtx;
    pthread_cond_t  work_cond;
    pthread_cond_t  wait_cond;
    int             work_pending;
    int             stop;
    zinf_logger_t  *logger;
} mt_sync_t;

static uint32_t mt_irq_lock(void *p) {
    pthread_mutex_lock(&((mt_sync_t *)p)->irq_mtx);
    return 0u;
}
static void mt_irq_unlock(void *p, uint32_t key) {
    (void)key;
    pthread_mutex_unlock(&((mt_sync_t *)p)->irq_mtx);
}
static void mt_io_lock(void *p) {
    pthread_mutex_lock(&((mt_sync_t *)p)->io_mtx);
}
static void mt_io_unlock(void *p) {
    pthread_mutex_unlock(&((mt_sync_t *)p)->io_mtx);
}
static void mt_notify_work(void *p) {
    mt_sync_t *s = (mt_sync_t *)p;
    pthread_mutex_lock(&s->wait_mtx);
    s->work_pending = 1;
    pthread_cond_signal(&s->work_cond);
    pthread_mutex_unlock(&s->wait_mtx);
}
static void mt_wait_batch(void *p, zinf_batch_id_t target) {
    mt_sync_t *s = (mt_sync_t *)p;
    pthread_mutex_lock(&s->wait_mtx);
    for (;;) {
        zinf_batch_result_t res;
        if (zinf_batch_status(s->logger, target, &res) != STORAGE_OK ||
            res.state != (uint8_t)ZINF_BATCH_PENDING) {
            break;
        }
        pthread_cond_wait(&s->wait_cond, &s->wait_mtx);
    }
    pthread_mutex_unlock(&s->wait_mtx);
}
static void mt_on_complete(const zinf_batch_result_t *res, void *p) {
    (void)res;
    mt_sync_t *s = (mt_sync_t *)p;
    pthread_mutex_lock(&s->wait_mtx);
    pthread_cond_broadcast(&s->wait_cond);
    pthread_mutex_unlock(&s->wait_mtx);
}

static void *mt_worker_fn(void *arg) {
    mt_sync_t *s = (mt_sync_t *)arg;
    for (;;) {
        while (zinf_has_work(s->logger)) {
            zinf_process(s->logger);
        }
        pthread_mutex_lock(&s->wait_mtx);
        if (s->stop && !zinf_has_work(s->logger)) {
            pthread_mutex_unlock(&s->wait_mtx);
            break;
        }
        if (!s->work_pending) {
            pthread_cond_wait(&s->work_cond, &s->wait_mtx);
        }
        s->work_pending = 0;
        pthread_mutex_unlock(&s->wait_mtx);
    }
    return NULL;
}

typedef struct {
    zinf_logger_t *logger;
    uint8_t        type_id;
    uint32_t       count;
} producer_arg_t;

static void *mt_producer_fn(void *arg) {
    producer_arg_t *pa = (producer_arg_t *)arg;
    for (uint32_t i = 0; i < pa->count; i++) {
        uint8_t wire[8];
        wire[0] = pa->type_id;
        wire[1] = (uint8_t)(i & 0xFFu);
        wire[2] = (uint8_t)((i >> 8) & 0xFFu);
        wire[3] = 0u;
        wire[4] = 0xAAu; wire[5] = 0x55u; wire[6] = 0x11u; wire[7] = 0x22u;
        zinf_timestamp_t ts = { .time_base = ZINF_TIME_BOOT_US, .value = (uint64_t)(i * 100u + pa->type_id) };
        while (zinf_submit(pa->logger, pa->type_id, wire, sizeof(wire), &ts, NULL) == STORAGE_ERR_QUEUE_FULL) {
            zinf_request_flush(pa->logger, NULL);
            sched_yield();
        }
        if ((i % 15u) == 14u) {
            zinf_flush(pa->logger);
        }
    }
    return NULL;
}

static void test_multithreaded_producers_and_worker(void) {
    TEST_BEGIN("multithreaded_producers_and_worker");

    zinf_ctx_t ctx;
    setup_ram_ctx(&ctx, 1024u, 3u, 4u);
    ASSERT_EQ(zinf_format(&ctx), STORAGE_OK);
    ASSERT_EQ(zinf_open(&ctx), STORAGE_OK);

    static uint8_t ws[2048];
    mt_sync_t sync;
    memset(&sync, 0, sizeof(sync));
    pthread_mutex_init(&sync.irq_mtx, NULL);
    pthread_mutex_init(&sync.io_mtx, NULL);
    pthread_mutex_init(&sync.wait_mtx, NULL);
    pthread_cond_init(&sync.work_cond, NULL);
    pthread_cond_init(&sync.wait_cond, NULL);

    zinf_logger_t logger;
    sync.logger = &logger;

    zinf_logger_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.ctx                  = &ctx;
    cfg.workspace            = ws;
    cfg.workspace_size       = sizeof(ws);
    cfg.on_complete          = mt_on_complete;
    cfg.complete_ctx         = &sync;
    cfg.lock_ops.irq_lock    = mt_irq_lock;
    cfg.lock_ops.irq_unlock  = mt_irq_unlock;
    cfg.lock_ops.io_lock     = mt_io_lock;
    cfg.lock_ops.io_unlock   = mt_io_unlock;
    cfg.lock_ops.notify_work = mt_notify_work;
    cfg.lock_ops.wait_batch  = mt_wait_batch;
    cfg.lock_ops.lock_ctx    = &sync;

    ASSERT_EQ(zinf_logger_init(&logger, &cfg), STORAGE_OK);

    pthread_t worker;
    pthread_create(&worker, NULL, mt_worker_fn, &sync);

    pthread_t producers[4];
    producer_arg_t pargs[4];
    for (int t = 0; t < 4; t++) {
        pargs[t].logger  = &logger;
        pargs[t].type_id = (uint8_t)(t + 1);
        pargs[t].count   = 50u;
        pthread_create(&producers[t], NULL, mt_producer_fn, &pargs[t]);
    }

    for (int t = 0; t < 4; t++) pthread_join(producers[t], NULL);
    ASSERT_EQ(zinf_close(&logger), STORAGE_OK);

    pthread_mutex_lock(&sync.wait_mtx);
    sync.stop = 1;
    pthread_cond_broadcast(&sync.work_cond);
    pthread_mutex_unlock(&sync.wait_mtx);
    pthread_join(worker, NULL);

    /* Verify exact count of 4 * 50 = 200 records durably committed and readable */
    ASSERT_EQ(ctx.next_seq, 200u);
    uint64_t total_counted = 0u;
    for (uint64_t s = ctx.metadata_sectors; s <= ctx.last_sector; s++) {
        uint8_t payload[PAYLOAD_SIZE];
        uint8_t hdr = 0u;
        ASSERT_EQ(raid_read_with_header(&ctx, s, payload, &hdr), STORAGE_OK);
        ASSERT_EQ(hdr, ZINF_HDR_TYPED_RECORDS);
        uint64_t first_seq = read_u64_le(payload + 4u);
        uint16_t cnt       = (uint16_t)payload[12] | ((uint16_t)payload[13] << 8);
        ASSERT_EQ(first_seq, total_counted);
        total_counted += cnt;
    }
    ASSERT_EQ(total_counted, 200u);

    pthread_cond_destroy(&sync.wait_cond);
    pthread_cond_destroy(&sync.work_cond);
    pthread_mutex_destroy(&sync.wait_mtx);
    pthread_mutex_destroy(&sync.io_mtx);
    pthread_mutex_destroy(&sync.irq_mtx);
    ram_driver.deinit(&ram_driver);
    TEST_END("multithreaded_producers_and_worker");
}

/* =========================================================================
   7. Ring / circular overwrite mode & retire-before-overwrite power-loss safety
   ========================================================================= */

static void verify_ring_committed_all_readable(zinf_ctx_t *ctx, uint64_t expected_min_records) {
    zinf_reader_t r;
    ASSERT_EQ(zinf_reader_init(&r, ctx), STORAGE_OK);
    zinf_record_view_t view;
    uint64_t count = 0u;
    uint64_t prev_seq = 0u;
    uint8_t rc;
    while ((rc = zinf_reader_next(&r, &view)) == STORAGE_OK) {
        if (count > 0u) {
            ASSERT_EQ((view.seq > prev_seq) ? 1 : 0, 1);
        }
        prev_seq = view.seq;
        count++;
    }
    ASSERT_EQ(rc, STORAGE_ERR_EOF);
    ASSERT_EQ(r.skipped_sectors, 0u);
    ASSERT_EQ((count >= expected_min_records) ? 1 : 0, 1);
}

static void test_ring_mode_wrap_and_power_loss_retire(void) {
    TEST_BEGIN("ring_mode_wrap_and_power_loss_retire");

    /* 4 metadata + 3 mirrors * 6 logical sectors = 22 total sectors */
    zinf_ctx_t ctx;
    setup_ram_ctx(&ctx, 22u, 3u, 4u);
    ram_driver_set_cache_mode(1);
    ASSERT_EQ(zinf_format_ring(&ctx), STORAGE_OK);
    ASSERT_NE((ctx.ckpt_flags & ZINF_CKPT_FLAG_RING_MODE), 0u);
    ASSERT_EQ(zinf_storage_ring_capacity(&ctx), 6u);

    /* Fill 6 sectors, then overwrite 9 more sectors (total 15 writes -> 2 wraps!) */
    for (uint32_t i = 0u; i < 15u; i++) {
        sensor_t s = { .temp = 20.0f + (float)i, .humidity = 50.0f + (float)i };
        uint8_t wire[8];
        ASSERT_EQ(sensor_t_to_wire(wire, &s), 8u);
        zinf_timestamp_t ts = { .time_base = ZINF_TIME_BOOT_MS, .value = (uint64_t)i * 100u };
        ASSERT_EQ(zinf_write_record(&ctx, ZINF_TYPE_SENSOR_T_ID, wire, 8u, &ts), STORAGE_OK);
    }

    ASSERT_NE((ctx.ckpt_flags & ZINF_CKPT_FLAG_RING_WRAPPED), 0u);
    ASSERT_EQ(ctx.ring_wraps, 2u);
    uint64_t first = 0u;
    ASSERT_EQ(zinf_storage_committed_sectors(&ctx, &first), 6u);

    /* Re-open after simulated reboot and verify exact chronological seq 9..14 */
    ram_driver_power_loss();
    zinf_ctx_t reopened;
    memset(&reopened, 0, sizeof(reopened));
    reopened.driver = &ram_driver;
    ASSERT_EQ(zinf_open(&reopened), STORAGE_OK);
    ASSERT_NE((reopened.ckpt_flags & ZINF_CKPT_FLAG_RING_MODE), 0u);
    ASSERT_NE((reopened.ckpt_flags & ZINF_CKPT_FLAG_RING_WRAPPED), 0u);
    ASSERT_EQ(reopened.ring_wraps, 2u);

    zinf_reader_t r;
    ASSERT_EQ(zinf_reader_init(&r, &reopened), STORAGE_OK);
    zinf_record_view_t rec;
    for (uint32_t expected_seq = 9u; expected_seq < 15u; expected_seq++) {
        ASSERT_EQ(zinf_reader_next(&r, &rec), STORAGE_OK);
        ASSERT_EQ(rec.seq, (uint64_t)expected_seq);
        ASSERT_EQ(rec.type_id, ZINF_TYPE_SENSOR_T_ID);
        ASSERT_EQ(rec.time_base, ZINF_TIME_BOOT_MS);
        ASSERT_EQ(rec.timestamp, (uint64_t)expected_seq * 100u);
        sensor_t decoded;
        ASSERT_EQ(sensor_t_from_wire(rec.wire, rec.wire_len, &decoded) ? 1 : 0, 1);
        ASSERT_EQ((decoded.temp == 20.0f + (float)expected_seq) ? 1 : 0, 1);
        ASSERT_EQ((decoded.humidity == 50.0f + (float)expected_seq) ? 1 : 0, 1);
    }
    ASSERT_EQ(zinf_reader_next(&r, &rec), STORAGE_ERR_EOF);
    ASSERT_EQ(r.skipped_sectors, 0u);

    /* Scrub wrapped ring volume after corrupting mirror 1 of one wrapped sector */
    uint8_t junk[SECTOR_SIZE];
    memset(junk, 0xEE, sizeof(junk));
    ASSERT_EQ(write_sector(&reopened, reopened.tail_sector + reopened.mirror_offset, junk), DRIVER_OK);
    ASSERT_EQ(zinf_storage_sync(&reopened), STORAGE_OK);
    zinf_scrub_report_t srep;
    ASSERT_EQ(zinf_scrub_volume(&reopened, &srep), STORAGE_OK);
    ASSERT_EQ(srep.checked, 6u);
    ASSERT_EQ(srep.healthy, 5u);
    ASSERT_EQ(srep.repaired, 1u);
    ASSERT_EQ(srep.unrecoverable, 0u);

    /* Power-loss matrix during ring overwrite (async FSM step-by-step interruption):
     * Crash after retire-ckpt, after retire-sync, after partial mirror overwrite,
     * after sync-data, and with 128-byte torn commit checkpoint! */
    for (int stage = 0; stage < 5; stage++) {
        zinf_ctx_t pctx;
        setup_ram_ctx(&pctx, 22u, 3u, 4u);
        ram_driver_reset_faults();
        ram_driver_set_cache_mode(1);
        ASSERT_EQ(zinf_format_ring(&pctx), STORAGE_OK);
        ASSERT_EQ(zinf_open(&pctx), STORAGE_OK);

        static uint8_t ws[1024];
        zinf_logger_t lg;
        zinf_logger_cfg_t cfg;
        memset(&cfg, 0, sizeof(cfg));
        cfg.ctx = &pctx;
        cfg.workspace = ws;
        cfg.workspace_size = sizeof(ws);
        ASSERT_EQ(zinf_logger_init(&lg, &cfg), STORAGE_OK);

        /* Fill ring completely (6 single-record batches -> 6 sectors) */
        for (uint32_t i = 0u; i < 6u; i++) {
            uint8_t wire[8] = { (uint8_t)i, 1, 2, 3, 4, 5, 6, 7 };
            ASSERT_EQ(zinf_submit(&lg, 1u, wire, 8u, NULL, NULL), STORAGE_OK);
            ASSERT_EQ(zinf_flush(&lg), STORAGE_OK);
        }

        /* Now queue batch 7 which forces retire-before-overwrite of sector 4 */
        uint8_t w7[8] = { 0x77, 0x77, 0x77, 0x77, 0, 0, 0, 0 };
        ASSERT_EQ(zinf_submit(&lg, 1u, w7, 8u, NULL, NULL), STORAGE_OK);
        ASSERT_EQ(zinf_request_flush(&lg, NULL), STORAGE_OK);

        if (stage == 0) {
            /* Step 1: retire ckpt written (not synced yet) -> power cut */
            ASSERT_EQ(zinf_process(&lg), STORAGE_OK);
            ASSERT_EQ(lg.fsm, ZINF_FSM_SYNC_RETIRE);
            ram_driver_power_loss();
        } else if (stage == 1) {
            /* Step 1+2: retire synced, mirror 0 overwritten -> power cut! */
            ASSERT_EQ(zinf_process(&lg), STORAGE_OK); /* retire ckpt */
            ASSERT_EQ(zinf_process(&lg), STORAGE_OK); /* sync retire */
            ASSERT_EQ(zinf_process(&lg), STORAGE_OK); /* overwrite mirror 0 */
            ram_driver_power_loss();
        } else if (stage == 2) {
            /* All 3 mirrors overwritten, Barrier 1 not synced -> power cut */
            while (lg.fsm != ZINF_FSM_SYNC_DATA) ASSERT_EQ(zinf_process(&lg), STORAGE_OK);
            ram_driver_power_loss();
        } else if (stage == 3) {
            /* Barrier 1 synced, commit ckpt torn (128 bytes persisted) -> power cut */
            while (lg.fsm != ZINF_FSM_WRITE_CKPT) ASSERT_EQ(zinf_process(&lg), STORAGE_OK);
            ram_driver_fail_on_write(ram_driver_write_count() + 1u, 128u);
            ASSERT_EQ(zinf_process(&lg), STORAGE_OK);
            ram_driver_reset_faults();
            ram_driver_power_loss();
        } else {
            /* Full commit completes cleanly */
            ASSERT_EQ(zinf_flush(&lg), STORAGE_OK);
            ram_driver_power_loss();
        }

        zinf_ctx_t recov;
        memset(&recov, 0, sizeof(recov));
        recov.driver = &ram_driver;
        ASSERT_EQ(zinf_open(&recov), STORAGE_OK);

        /* EVERY committed sector in the recovered checkpoint MUST be 100% readable (0 gaps)! */
        verify_ring_committed_all_readable(&recov, 5u);

        /* Appending after crash recovery must continue cleanly without errors */
        uint8_t post_w[8] = { 0x99, 0x88, 0x77, 0x66, 0, 0, 0, 0 };
        ASSERT_EQ(zinf_write_record(&recov, 1u, post_w, 8u, NULL), STORAGE_OK);
        verify_ring_committed_all_readable(&recov, 6u);
        ram_driver.deinit(&ram_driver);
    }

    TEST_END("ring_mode_wrap_and_power_loss_retire");
}

/* =========================================================================
   8. Embedded readback cursor (seek_seq, skipped-sector gaps, mixed types)
   ========================================================================= */

static void test_embedded_readback_and_seek_seq(void) {
    TEST_BEGIN("embedded_readback_and_seek_seq");

    zinf_ctx_t ctx;
    setup_ram_ctx(&ctx, 128u, 3u, 4u);
    ASSERT_EQ(zinf_format(&ctx), STORAGE_OK);
    ASSERT_EQ(zinf_open(&ctx), STORAGE_OK);

    /* Write 30 mixed records across multiple 0x82 sectors via async logger */
    static uint8_t ws[1024];
    zinf_logger_t lg;
    zinf_logger_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.ctx = &ctx;
    cfg.workspace = ws;
    cfg.workspace_size = sizeof(ws);
    ASSERT_EQ(zinf_logger_init(&lg, &cfg), STORAGE_OK);

    for (uint32_t i = 0u; i < 30u; i++) {
        sensor_t s = { .temp = 10.0f + (float)i, .humidity = 40.0f + (float)i * 0.5f };
        uint8_t wire[8];
        sensor_t_to_wire(wire, &s);
        zinf_timestamp_t ts = { .time_base = ZINF_TIME_UTC_US, .value = 1700000000000000ULL + (uint64_t)i * 500u };
        ASSERT_EQ(zinf_submit(&lg, (uint8_t)((i % 2u) + 1u), wire, 8u, &ts, NULL), STORAGE_OK);
        if ((i % 10u) == 9u) {
            ASSERT_EQ(zinf_flush(&lg), STORAGE_OK);
        }
    }
    ASSERT_EQ(zinf_close(&lg), STORAGE_OK);

    /* Resume from seq 17 (simulating BLE/LoRa telemetry offload after reconnect) */
    zinf_reader_t r;
    ASSERT_EQ(zinf_reader_init(&r, &ctx), STORAGE_OK);
    ASSERT_EQ(zinf_reader_seek_seq(&r, 17u), STORAGE_OK);
    zinf_record_view_t v;
    uint32_t seen = 0u;
    while (zinf_reader_next(&r, &v) == STORAGE_OK) {
        ASSERT_EQ(v.seq, 17u + seen);
        ASSERT_EQ(v.type_id, (uint8_t)(((17u + seen) % 2u) + 1u));
        ASSERT_EQ(v.time_base, ZINF_TIME_UTC_US);
        sensor_t s;
        ASSERT_EQ(sensor_t_from_wire(v.wire, v.wire_len, &s) ? 1 : 0, 1);
        ASSERT_EQ((s.temp == 10.0f + (float)(17u + seen)) ? 1 : 0, 1);
        seen++;
    }
    ASSERT_EQ(seen, 13u);

    /* Seeking beyond end returns STORAGE_ERR_EOF */
    ASSERT_EQ(zinf_reader_seek_seq(&r, 30u), STORAGE_ERR_EOF);

    /* Corrupt all 3 mirrors of logical sector 5 -> reader skips sector & reports skipped_sectors == 1 */
    uint8_t bad[SECTOR_SIZE];
    memset(bad, 0xFF, sizeof(bad));
    for (uint8_t m = 0u; m < ctx.mirror_count; m++) {
        ASSERT_EQ(write_sector(&ctx, 5u + (uint64_t)m * ctx.mirror_offset, bad), DRIVER_OK);
    }
    ASSERT_EQ(zinf_reader_init(&r, &ctx), STORAGE_OK);
    uint32_t surviving = 0u;
    while (zinf_reader_next(&r, &v) == STORAGE_OK) {
        surviving++;
    }
    ASSERT_EQ(r.skipped_sectors, 1u);
    ASSERT_EQ(surviving, 20u); /* 3 batches of 10 records, middle sector corrupted -> 20 survive */

    ram_driver.deinit(&ram_driver);
    TEST_END("embedded_readback_and_seek_seq");
}

/* =========================================================================
   9. Card hot-swap / remount lifecycle & zinf_media_monitor
   ========================================================================= */

typedef struct {
    bool present;
} mock_cd_t;

static bool mock_card_present(void *u) {
    return ((mock_cd_t *)u)->present;
}

static void test_card_hotswap_and_remount(void) {
    TEST_BEGIN("card_hotswap_and_remount");

    zinf_ctx_t ctx;
    setup_ram_ctx(&ctx, 64u, 3u, 4u);
    ASSERT_EQ(zinf_format(&ctx), STORAGE_OK);
    ASSERT_EQ(zinf_open(&ctx), STORAGE_OK);

    static uint8_t ws[512];
    zinf_logger_t lg;
    zinf_logger_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.ctx = &ctx;
    cfg.workspace = ws;
    cfg.workspace_size = sizeof(ws);
    ASSERT_EQ(zinf_logger_init(&lg, &cfg), STORAGE_OK);

    mock_cd_t cd = { .present = true };
    zinf_media_monitor_t mon;
    ASSERT_EQ(zinf_media_monitor_init(&mon, &ctx, &lg, mock_card_present, &cd, false, ZINF_FMT_LINEAR), STORAGE_OK);

    /* Write record on Card 1 */
    uint8_t w1[8] = { 1, 2, 3, 4, 5, 6, 7, 8 };
    ASSERT_EQ(zinf_submit(&lg, 1u, w1, 8u, NULL, NULL), STORAGE_OK);
    ASSERT_EQ(zinf_flush(&lg), STORAGE_OK);
    ASSERT_EQ(zinf_media_poll(&mon), ZINF_MEDIA_UNCHANGED);

    /* Remove Card 1 -> monitor closes logger & deinits driver */
    cd.present = false;
    ASSERT_EQ(zinf_media_poll(&mon), ZINF_MEDIA_REMOVED);
    ASSERT_EQ(ctx.is_open, 0u);
    ASSERT_EQ(zinf_submit(&lg, 1u, w1, 8u, NULL, NULL), STORAGE_ERR_CLOSED);

    /* Insert a blank non-ZINF Card 2 with auto_format_if_blank = false -> INSERT_ERR, untouched */
    ram_driver_drop_buffer();
    cd.present = true;
    ASSERT_EQ(zinf_media_poll(&mon), ZINF_MEDIA_INSERT_ERR);
    ASSERT_EQ(mon.last_status, STORAGE_ERR_INVALID_FORMAT);

    /* Remove and re-insert blank Card 2 with auto_format_if_blank = true (Ring mode!) */
    cd.present = false;
    ASSERT_EQ(zinf_media_poll(&mon), ZINF_MEDIA_REMOVED);
    mon.auto_format_if_blank = true;
    mon.format_flags         = ZINF_FMT_RING;
    ram_driver_drop_buffer();
    cd.present = true;
    ASSERT_EQ(zinf_media_poll(&mon), ZINF_MEDIA_INSERTED);
    ASSERT_EQ(mon.last_status, STORAGE_OK);
    ASSERT_EQ(ctx.is_open, 1u);
    ASSERT_NE((ctx.ckpt_flags & ZINF_CKPT_FLAG_RING_MODE), 0u);

    /* Logger is reopened automatically on same static workspace! */
    uint8_t w2[8] = { 9, 8, 7, 6, 5, 4, 3, 2 };
    ASSERT_EQ(zinf_submit(&lg, 1u, w2, 8u, NULL, NULL), STORAGE_OK);
    ASSERT_EQ(zinf_flush(&lg), STORAGE_OK);

    zinf_reader_t r;
    ASSERT_EQ(zinf_reader_init(&r, &ctx), STORAGE_OK);
    zinf_record_view_t v;
    ASSERT_EQ(zinf_reader_next(&r, &v), STORAGE_OK);
    ASSERT_EQ(v.seq, 0u);
    ASSERT_EQ(memcmp(v.wire, w2, 8u), 0);
    ASSERT_EQ(zinf_reader_next(&r, &v), STORAGE_ERR_EOF);

    ASSERT_EQ(zinf_close(&lg), STORAGE_OK);
    ASSERT_EQ(zinf_close_ctx(&ctx), STORAGE_OK);
    TEST_END("card_hotswap_and_remount");
}

void run_durable_async_tests(void) {
    printf("\n--- Durable v5, Async Logger & Driver tests ---\n");
    test_v5_non_destructive_open_and_format();
    test_v5_alternating_checkpoints_and_range_validation();
    test_power_loss_interruption_matrix();
    test_async_queue_flush_isolation_and_full();
    test_sd_driver_csd_and_shared_spi_bus();
    test_multithreaded_producers_and_worker();
    test_ring_mode_wrap_and_power_loss_retire();
    test_embedded_readback_and_seek_seq();
    test_card_hotswap_and_remount();
}
