/* Linux block device example — works unchanged on:
 *   - Linux loopback devices (/dev/loop0) or raw disk images
 *   - Raspberry Pi 4 block storage (/dev/mmcblk0p2, USB drives)
 *   - SATA and NVMe SSDs (/dev/sda, /dev/nvme0n1p1), including 4Kn drives
 *
 * Build with GNU Make (one-line integration):
 *   make -C examples/linux_block
 * Usage:
 *   ./build/example_linux_block <image_or_block_device> [--format]
 */
#include <stdio.h>
#include <string.h>
#include "zinf.h"
#include "linux_driver.h"

static uint8_t g_workspace[4096];

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <device_or_image> [--format]\n", argv[0]);
        return 1;
    }
    const char *path = argv[1];
    int do_format = (argc >= 3 && strcmp(argv[2], "--format") == 0);

    driver_t drv;
    linux_driver_ctx_t drv_ctx;
    linux_driver_cfg_t drv_cfg = {
        .path        = path,
        .sector_size = SECTOR_SIZE,
        .use_direct  = true,
    };
    if (linux_driver_init_instance(&drv, &drv_ctx, &drv_cfg) != DRIVER_OK) {
        fprintf(stderr, "Failed to configure linux driver\n");
        return 1;
    }

    zinf_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.driver = &drv;
    if (setup_storage(&ctx) != STORAGE_OK) {
        fprintf(stderr, "Failed to open %s\n", path);
        return 1;
    }

    if (do_format) {
        if (zinf_format(&ctx) != STORAGE_OK) {
            fprintf(stderr, "zinf_format failed\n");
            drv.deinit(&drv);
            return 1;
        }
    }

    uint8_t rc = zinf_open(&ctx);
    if (rc != STORAGE_OK) {
        fprintf(stderr, "zinf_open failed (rc=%u) — pass --format to initialize\n", rc);
        drv.deinit(&drv);
        return 1;
    }

    zinf_logger_t logger;
    zinf_logger_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.ctx            = &ctx;
    cfg.workspace      = g_workspace;
    cfg.workspace_size = sizeof(g_workspace);
    if (zinf_logger_init(&logger, &cfg) != STORAGE_OK) {
        drv.deinit(&drv);
        return 1;
    }

    env_t e = { .temp = 21.75f, .humidity = 44.25f };
    uint8_t wire[ZINF_TYPE_ENV_T_WIRE_SIZE];
    env_t_to_wire(wire, &e);
    zinf_timestamp_t ts = { .time_base = ZINF_TIME_UTC_MS, .value = 1797170400000ULL };
    zinf_submit(&logger, ZINF_TYPE_ENV_T_ID, wire, sizeof(wire), &ts, NULL);
    rc = zinf_close(&logger);
    drv.deinit(&drv);
    printf("linux_block example rc=%u (session=%u, next_seq=%llu)\n",
           rc, ctx.boot_session, (unsigned long long)ctx.next_seq);
    return (rc == STORAGE_OK || rc == STORAGE_WARN_DEGRADED) ? 0 : 1;
}
