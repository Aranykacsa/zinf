/* One-line CMake integration example using ZINF fixed-workspace async logger. */
#include <stdio.h>
#include <string.h>
#include "zinf.h"
#include "ram_driver.h"

static uint8_t g_workspace[2048];

int main(void) {
    ram_driver_set_capacity(1024u);

    zinf_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.driver = &ram_driver;
    if (setup_storage(&ctx) != STORAGE_OK) return 1;
    if (zinf_format(&ctx) != STORAGE_OK) return 2;
    if (zinf_open(&ctx) != STORAGE_OK) return 3;

    zinf_logger_t logger;
    zinf_logger_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.ctx            = &ctx;
    cfg.workspace      = g_workspace;
    cfg.workspace_size = sizeof(g_workspace);
    if (zinf_logger_init(&logger, &cfg) != STORAGE_OK) return 4;

    env_t e = { .temp = 19.5f, .humidity = 48.0f };
    uint8_t wire[ZINF_TYPE_ENV_T_WIRE_SIZE];
    env_t_to_wire(wire, &e);
    if (zinf_submit(&logger, ZINF_TYPE_ENV_T_ID, wire, sizeof(wire), NULL, NULL) != STORAGE_OK)
        return 5;

    if (zinf_flush(&logger) != STORAGE_OK) return 6;
    if (zinf_close(&logger) != STORAGE_OK) return 7;
    printf("baremetal_cmake example OK: next_seq=%llu\n", (unsigned long long)ctx.next_seq);
    ram_driver.deinit(&ram_driver);
    return 0;
}
