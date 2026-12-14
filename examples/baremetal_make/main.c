/* Bare-metal integration example (GNU Make one-line include).
 * Demonstrates fixed-workspace async submission, mixed record types,
 * optional timestamps (UTC & boot-relative, ms & us), main-loop zinf_process(),
 * explicit format vs non-destructive open, and orderly close. */
#include <stdio.h>
#include <string.h>
#include "zinf.h"
#include "ram_driver.h"

static uint8_t g_workspace[2048];
static uint32_t g_completed_batches = 0u;

static void on_batch_done(const zinf_batch_result_t *res, void *user) {
    (void)user;
    if (res->state == ZINF_BATCH_COMMITTED) {
        g_completed_batches++;
    }
}

int main(void) {
    ram_driver_set_capacity(1024u);

    zinf_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.driver = &ram_driver;
    if (setup_storage(&ctx) != STORAGE_OK) return 1;

    /* Opening unformatted media fails cleanly without modifying bytes */
    if (zinf_open(&ctx) != STORAGE_ERR_INVALID_FORMAT) return 2;

    /* Explicit format creates Format v5 alternating checkpoints */
    if (zinf_format(&ctx) != STORAGE_OK) return 3;
    if (zinf_open(&ctx) != STORAGE_OK) return 4;

    zinf_logger_t logger;
    zinf_logger_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.ctx            = &ctx;
    cfg.workspace      = g_workspace;
    cfg.workspace_size = sizeof(g_workspace);
    cfg.on_complete    = on_batch_done;

    if (zinf_logger_init(&logger, &cfg) != STORAGE_OK) return 5;

    env_t env = { .temp = 24.25f, .humidity = 51.5f };
    uint8_t env_wire[ZINF_TYPE_ENV_T_WIRE_SIZE];
    env_t_to_wire(env_wire, &env);
    zinf_timestamp_t ts_boot = { .time_base = ZINF_TIME_BOOT_MS, .value = 120u };
    zinf_batch_id_t bid = 0u;
    if (zinf_submit(&logger, ZINF_TYPE_ENV_T_ID, env_wire, sizeof(env_wire), &ts_boot, &bid) != STORAGE_OK)
        return 6;

    imu_t imu = { .ax = 10, .ay = -20, .az = 981, .status = 1u };
    uint8_t imu_wire[ZINF_TYPE_IMU_T_WIRE_SIZE];
    imu_t_to_wire(imu_wire, &imu);
    zinf_timestamp_t ts_utc = { .time_base = ZINF_TIME_UTC_US, .value = 1797170400123456ULL };
    if (zinf_submit(&logger, ZINF_TYPE_IMU_T_ID, imu_wire, sizeof(imu_wire), &ts_utc, &bid) != STORAGE_OK)
        return 7;

    /* Non-blocking flush request + bare-metal main-loop incremental progress */
    zinf_batch_id_t flush_id = 0u;
    if (zinf_request_flush(&logger, &flush_id) != STORAGE_OK) return 8;
    while (zinf_has_work(&logger)) {
        zinf_process(&logger); /* At most one sector write or sync barrier per call */
    }

    if (zinf_close(&logger) != STORAGE_OK) return 9;
    printf("baremetal_make example OK: committed %u batch(es), session=%u, next_seq=%llu\n",
           g_completed_batches, ctx.boot_session, (unsigned long long)ctx.next_seq);
    ram_driver.deinit(&ram_driver);
    return 0;
}
