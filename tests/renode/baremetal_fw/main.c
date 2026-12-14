/* Bare-metal STM32F4 Renode acceptance & power-loss firmware.
 *
 * Control mailbox in top SRAM (written by Renode monitor before `start`):
 *   0x2001FF00: mode
 *     1 = OPEN_ONLY       (non-destructive open test on non-ZINF / damaged image)
 *     2 = FORMAT_AND_WRITE (bare-metal phase of BM -> Zephyr -> Studio scenario:
 *                           format, open, shared-SPI sensor read, ISR submit,
 *                           queue saturation, flush isolation, mixed types & ts)
 *     3 = INTERRUPT_STAGE (commit Batch 1, then halt/cut power at stage in 0x2001FF04:
 *                           1 = mid data write, 2 = Barrier 1 sync, 3 = checkpoint write)
 *     4 = RECOVER_APPEND  (reopen interrupted image, append Batch 3, close)
 *   0x2001FF04: parameter (stage for mode 3)
 */
#include <stdint.h>
#include <stddef.h>
#include <string.h>

#include "zinf.h"
#include "stm32f4_spi_sd.h"

/* Mailbox registers in reserved top SRAM */
#define MAILBOX_MODE   (*(volatile uint32_t *)0x2001FF00u)
#define MAILBOX_PARAM  (*(volatile uint32_t *)0x2001FF04u)

/* Minimal STM32F4 USART2 (0x40004400) for console output in Renode */
#define RCC_AHB1ENR    (*(volatile uint32_t *)0x40023830u)
#define RCC_APB1ENR    (*(volatile uint32_t *)0x40023840u)
#define GPIOA_MODER    (*(volatile uint32_t *)0x40020000u)
#define GPIOA_AFRL     (*(volatile uint32_t *)0x40020020u)
#define USART2_SR      (*(volatile uint32_t *)0x40004400u)
#define USART2_DR      (*(volatile uint32_t *)0x40004404u)
#define USART2_BRR     (*(volatile uint32_t *)0x40004408u)
#define USART2_CR1     (*(volatile uint32_t *)0x4000440Cu)

/* NVIC registers for software-triggered IRQ #6 (EXTI0) */
#define NVIC_ISER0     (*(volatile uint32_t *)0xE000E100u)
#define NVIC_STIR      (*(volatile uint32_t *)0xE000EF00u)

static void uart_init(void) {
    RCC_AHB1ENR |= (1u << 0);  /* GPIOA */
    RCC_APB1ENR |= (1u << 17); /* USART2 */
    /* PA2 = AF7 (USART2_TX) */
    GPIOA_MODER = (GPIOA_MODER & ~(3u << 4)) | (2u << 4);
    GPIOA_AFRL  = (GPIOA_AFRL  & ~(0xFu << 8)) | (7u << 8);
    USART2_BRR  = 16000000u / 115200u;
    USART2_CR1  = (1u << 13) | (1u << 3); /* UE | TE */
}

static void uart_putc(char c) {
    while ((USART2_SR & (1u << 7)) == 0u) {}
    USART2_DR = (uint32_t)(uint8_t)c;
}

static void uart_puts(const char *s) {
    while (*s) uart_putc(*s++);
}

static void uart_put_u64(uint64_t v) {
    char buf[24];
    int n = 0;
    if (v == 0u) { uart_putc('0'); return; }
    while (v > 0u) { buf[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    while (n > 0) uart_putc(buf[--n]);
}

static void uart_put_hex8(uint8_t v) {
    static const char H[] = "0123456789ABCDEF";
    uart_putc(H[(v >> 4) & 0xFu]);
    uart_putc(H[v & 0xFu]);
}

/* Cortex-M PRIMASK critical section for ISR-safe zinf_submit() */
static uint32_t arm_irq_lock(void *ctx) {
    (void)ctx;
    uint32_t primask;
    __asm__ volatile("mrs %0, primask; cpsid i" : "=r"(primask) :: "memory");
    return primask;
}

static void arm_irq_unlock(void *ctx, uint32_t key) {
    (void)ctx;
    __asm__ volatile("msr primask, %0" :: "r"(key) : "memory");
}

/* Shared state for EXTI0_IRQHandler ISR submission test */
static zinf_logger_t   *g_isr_logger = NULL;
static uint8_t          g_isr_type_id = 0u;
static uint8_t          g_isr_wire[16];
static uint16_t         g_isr_wire_len = 0u;
static zinf_timestamp_t g_isr_ts;
static volatile uint8_t g_isr_rc = 0xFFu;
static volatile uint8_t g_isr_fired = 0u;

void EXTI0_IRQHandler(void) {
    if (g_isr_logger) {
        g_isr_rc = zinf_submit(g_isr_logger, g_isr_type_id, g_isr_wire, g_isr_wire_len, &g_isr_ts, NULL);
    }
    g_isr_fired = 1u;
}

static uint8_t submit_from_irq(zinf_logger_t *log, uint8_t type_id,
                               const void *wire, uint16_t len, const zinf_timestamp_t *ts) {
    g_isr_logger   = log;
    g_isr_type_id  = type_id;
    memcpy(g_isr_wire, wire, len);
    g_isr_wire_len = len;
    g_isr_ts       = *ts;
    g_isr_rc       = 0xFFu;
    g_isr_fired    = 0u;

    NVIC_ISER0 |= (1u << 6); /* Enable IRQ 6 (EXTI0) */
    NVIC_STIR   = 6u;        /* Software-trigger IRQ 6! */
    __asm__ volatile("dsb; isb");
    while (!g_isr_fired) {}
    return g_isr_rc;
}

/* Shared-bus lock tracking */
static volatile uint32_t g_bus_locks = 0u;
static void bm_bus_lock(void *ctx)   { (void)ctx; g_bus_locks++; }
static void bm_bus_unlock(void *ctx) { (void)ctx; }

static zinf_stm32f4_spi_bus_t g_spi_bus;
static uint8_t g_workspace[2048];
static volatile uint32_t g_cb_committed = 0u;
static volatile zinf_batch_id_t g_cb_last_id = 0u;

static void on_batch_complete(const zinf_batch_result_t *res, void *user) {
    (void)user;
    if (res->state == ZINF_BATCH_COMMITTED) {
        g_cb_committed++;
        g_cb_last_id = res->id;
    }
}

static int init_hardware_and_sd(zinf_ctx_t *ctx) {
    zinf_stm32f4_spi_cfg_t spi_cfg;
    memset(&spi_cfg, 0, sizeof(spi_cfg));
    spi_cfg.spi_base     = ZINF_STM32F4_SPI1_BASE;
    spi_cfg.apb_clock_hz = 16000000u;
    spi_cfg.spi_af       = 5u;
    spi_cfg.sck_port     = ZINF_STM32F4_GPIOA; spi_cfg.sck_pin  = 5u;
    spi_cfg.miso_port    = ZINF_STM32F4_GPIOA; spi_cfg.miso_pin = 6u;
    spi_cfg.mosi_port    = ZINF_STM32F4_GPIOA; spi_cfg.mosi_pin = 7u;
    spi_cfg.cs_port      = ZINF_STM32F4_GPIOA; spi_cfg.cs_pin   = 4u;
    spi_cfg.bus_lock     = bm_bus_lock;
    spi_cfg.bus_unlock   = bm_bus_unlock;

    if (zinf_stm32f4_sd_init(&g_spi_bus, &spi_cfg) != DRIVER_OK) return -1;
    /* Initialize companion SPI sensor CS on PC4 (shares SPI1 with SD card) */
    zinf_stm32f4_spi_init_cs(ZINF_STM32F4_GPIOC, 4u);

    memset(ctx, 0, sizeof(*ctx));
    ctx->driver = &sd_driver;
    if (setup_storage(ctx) != STORAGE_OK) return -2;

    uart_puts("[BM] SD_INIT_OK sectors=");
    uart_put_u64(sd_driver.total_sectors);
    uart_puts("\n");
    return 0;
}

/* ---- Mode 1: Non-destructive open test ---- */
static void run_mode_open_only(void) {
    zinf_ctx_t ctx;
    if (init_hardware_and_sd(&ctx) != 0) {
        uart_puts("[BM] ERROR sd_init\n");
        return;
    }
    uint8_t rc = zinf_open(&ctx);
    uart_puts("[BM] OPEN_ONLY rc=");
    uart_put_u64(rc);
    uart_puts("\n[BM] DONE\n");
}

/* ---- Mode 2: Format + mixed types + timestamps + ISR + shared SPI + flush isolation ---- */
static void run_mode_format_and_write(void) {
    zinf_ctx_t ctx;
    if (init_hardware_and_sd(&ctx) != 0) {
        uart_puts("[BM] ERROR sd_init\n");
        return;
    }

    if (zinf_format(&ctx) != STORAGE_OK) { uart_puts("[BM] ERROR format\n"); return; }
    if (zinf_open(&ctx) != STORAGE_OK)   { uart_puts("[BM] ERROR open\n"); return; }

    /* Shared-SPI sensor check #1 before logger writes */
    uint8_t s_tx[2] = { 0x01u, 0x02u };
    uint8_t s_rx[2] = { 0u, 0u };
    zinf_stm32f4_spi_transfer_device(&g_spi_bus, ZINF_STM32F4_GPIOC, 4u, s_tx, s_rx, 2u);

    /* Quick queue-saturation test using a tiny 128-byte workspace before main logging */
    {
        uint8_t tiny_ws[128];
        zinf_logger_t sat_log;
        zinf_logger_cfg_t scfg;
        memset(&scfg, 0, sizeof(scfg));
        scfg.ctx            = &ctx;
        scfg.workspace      = tiny_ws;
        scfg.workspace_size = sizeof(tiny_ws);
        if (zinf_logger_init(&sat_log, &scfg) != STORAGE_OK) {
            uart_puts("[BM] ERROR sat_init\n");
            return;
        }
        uint8_t dummy[16];
        memset(dummy, 0x55, sizeof(dummy));
        int saw_full = 0;
        for (int i = 0; i < 16; i++) {
            if (zinf_submit(&sat_log, 1u, dummy, sizeof(dummy), NULL, NULL) == STORAGE_ERR_QUEUE_FULL) {
                saw_full = 1;
                break;
            }
        }
        if (!saw_full) { uart_puts("[BM] ERROR no_queue_full\n"); return; }
        /* Do not flush sat_log — discard test instance cleanly */
    }

    zinf_logger_t logger;
    zinf_logger_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.ctx                 = &ctx;
    cfg.workspace           = g_workspace;
    cfg.workspace_size      = sizeof(g_workspace);
    cfg.on_complete         = on_batch_complete;
    cfg.lock_ops.irq_lock   = arm_irq_lock;
    cfg.lock_ops.irq_unlock = arm_irq_unlock;
    if (zinf_logger_init(&logger, &cfg) != STORAGE_OK) {
        uart_puts("[BM] ERROR logger_init\n");
        return;
    }

    uint8_t ew[ZINF_TYPE_ENV_T_WIRE_SIZE];
    uint8_t iw[ZINF_TYPE_IMU_T_WIRE_SIZE];
    zinf_timestamp_t ts;

    /* Rec 0: env_t(21.5, 45.0), boot_ms = 10 */
    env_t e0 = { .temp = 21.5f, .humidity = 45.0f };
    env_t_to_wire(ew, &e0);
    ts.time_base = ZINF_TIME_BOOT_MS; ts.value = 10u;
    if (zinf_submit(&logger, ZINF_TYPE_ENV_T_ID, ew, sizeof(ew), &ts, NULL) != STORAGE_OK) return;

    /* Rec 1: imu_t(-12, 34, 981, 1) submitted from REAL Cortex-M4 IRQ handler, utc_ms */
    imu_t i1 = { .ax = -12, .ay = 34, .az = 981, .status = 1u };
    imu_t_to_wire(iw, &i1);
    ts.time_base = ZINF_TIME_UTC_MS; ts.value = 1797170400123ULL;
    if (submit_from_irq(&logger, ZINF_TYPE_IMU_T_ID, iw, sizeof(iw), &ts) != STORAGE_OK) {
        uart_puts("[BM] ERROR irq_submit1\n");
        return;
    }

    /* Rec 2: env_t(0.0, 0.0) all-zero, absent timestamp */
    env_t e2 = { .temp = 0.0f, .humidity = 0.0f };
    env_t_to_wire(ew, &e2);
    if (zinf_submit(&logger, ZINF_TYPE_ENV_T_ID, ew, sizeof(ew), NULL, NULL) != STORAGE_OK) return;

    /* Rec 3: imu_t(5, -6, 982, 2) from IRQ handler, boot_us = 25500 */
    imu_t i3 = { .ax = 5, .ay = -6, .az = 982, .status = 2u };
    imu_t_to_wire(iw, &i3);
    ts.time_base = ZINF_TIME_BOOT_US; ts.value = 25500u;
    if (submit_from_irq(&logger, ZINF_TYPE_IMU_T_ID, iw, sizeof(iw), &ts) != STORAGE_OK) {
        uart_puts("[BM] ERROR irq_submit3\n");
        return;
    }

    /* Rec 4: env_t(22.25, 46.5), utc_us */
    env_t e4 = { .temp = 22.25f, .humidity = 46.5f };
    env_t_to_wire(ew, &e4);
    ts.time_base = ZINF_TIME_UTC_US; ts.value = 1797170400500250ULL;
    if (zinf_submit(&logger, ZINF_TYPE_ENV_T_ID, ew, sizeof(ew), &ts, NULL) != STORAGE_OK) return;

    /* Rec 5: imu_t(11, 22, 983, 3), boot_ms = 50 (same offset Zephyr will use in Session 2) */
    imu_t i5 = { .ax = 11, .ay = 22, .az = 983, .status = 3u };
    imu_t_to_wire(iw, &i5);
    ts.time_base = ZINF_TIME_BOOT_MS; ts.value = 50u;
    if (zinf_submit(&logger, ZINF_TYPE_IMU_T_ID, iw, sizeof(iw), &ts, NULL) != STORAGE_OK) return;

    /* Flush isolation: seal Batch 1 (Recs 0..5), then immediately submit Rec 6 to Batch 2 */
    zinf_batch_id_t flush1 = 0u, batch2 = 0u;
    if (zinf_request_flush(&logger, &flush1) != STORAGE_OK) return;

    env_t e6 = { .temp = 23.0f, .humidity = 47.0f };
    env_t_to_wire(ew, &e6);
    ts.time_base = ZINF_TIME_BOOT_MS; ts.value = 90u;
    if (zinf_submit(&logger, ZINF_TYPE_ENV_T_ID, ew, sizeof(ew), &ts, &batch2) != STORAGE_OK) return;
    if (batch2 == flush1) { uart_puts("[BM] ERROR flush_not_isolated\n"); return; }

    /* Drive main-loop zinf_process() incrementally, interleaving shared-bus sensor read! */
    int sensor_mid_ok = 0;
    uint8_t s_rx2[2] = { 0u, 0u };
    for (;;) {
        zinf_batch_result_t st;
        zinf_batch_status(&logger, flush1, &st);
        if (st.state == ZINF_BATCH_COMMITTED) break;
        if (st.state == ZINF_BATCH_FAILED) { uart_puts("[BM] ERROR batch1_failed\n"); return; }
        zinf_process(&logger);
        if (!sensor_mid_ok) {
            zinf_stm32f4_spi_transfer_device(&g_spi_bus, ZINF_STM32F4_GPIOC, 4u, s_tx, s_rx2, 2u);
            sensor_mid_ok = 1;
        }
    }

    /* Batch 2 must still be pending right after flush1 completed */
    zinf_batch_result_t st2;
    zinf_batch_status(&logger, batch2, &st2);
    if (st2.state != ZINF_BATCH_PENDING) { uart_puts("[BM] ERROR batch2_not_pending\n"); return; }

    /* Close drains Batch 2 cleanly */
    if (zinf_close(&logger) != STORAGE_OK) { uart_puts("[BM] ERROR close\n"); return; }

    uart_puts("[BM] PHASE1_OK session=");
    uart_put_u64(ctx.boot_session);
    uart_puts(" next_seq=");
    uart_put_u64(ctx.next_seq);
    uart_puts(" last=");
    uart_put_u64(ctx.last_sector);
    uart_puts(" cb=");
    uart_put_u64(g_cb_committed);
    uart_puts(" sensor=");
    uart_put_hex8(s_rx[0]); uart_put_hex8(s_rx[1]);
    uart_putc('/');
    uart_put_hex8(s_rx2[0]); uart_put_hex8(s_rx2[1]);
    uart_puts("\n[BM] DONE\n");
}

/* ---- Mode 3: Renode power-loss interruption hook ---- */
static driver_t g_wrapped_drv;
static int (*g_orig_write_block)(driver_t *, uint64_t, const uint8_t *);
static int (*g_orig_write_blocks)(driver_t *, uint64_t, const uint8_t *, uint32_t);
static int (*g_orig_sync)(driver_t *);
static uint32_t g_cut_stage = 0u; /* 1=mid-data, 2=sync1, 3=ckpt-write */
static uint32_t g_armed = 0u;
static uint32_t g_w_seen = 0u;
static uint32_t g_s_seen = 0u;

static void trigger_power_cut(const char *tag) {
    uart_puts("[BM] POWER_CUT ");
    uart_puts(tag);
    uart_puts("\n");
    for (;;) { __asm__ volatile("wfi"); }
}

static int wrap_write_block(driver_t *self, uint64_t lba, const uint8_t *buf) {
    if (g_armed) {
        g_w_seen++;
        if (g_cut_stage == 1u && g_w_seen == 2u) {
            trigger_power_cut("DATA_WRITE");
        }
        if (g_cut_stage == 3u && lba <= 1u) {
            /* Simulate torn checkpoint sector (only first 64 bytes written before power loss) */
            uint8_t torn[512];
            memset(torn, 0xFF, sizeof(torn));
            memcpy(torn, buf, 64u);
            (void)g_orig_write_block(self, lba, torn);
            trigger_power_cut("CKPT_TORN");
        }
    }
    return g_orig_write_block(self, lba, buf);
}

static int wrap_write_blocks(driver_t *self, uint64_t lba, const uint8_t *buf, uint32_t count) {
    if (count == 1u) return wrap_write_block(self, lba, buf);
    return g_orig_write_blocks(self, lba, buf, count);
}

static int wrap_sync(driver_t *self) {
    if (g_armed) {
        g_s_seen++;
        if (g_cut_stage == 2u && g_s_seen == 1u) {
            trigger_power_cut("SYNC_DATA");
        }
    }
    return g_orig_sync(self);
}

static void run_mode_interrupt_stage(uint32_t stage) {
    zinf_ctx_t ctx;
    if (init_hardware_and_sd(&ctx) != 0) { uart_puts("[BM] ERROR sd_init\n"); return; }

    g_wrapped_drv       = sd_driver;
    g_orig_write_block  = sd_driver.write_block;
    g_orig_write_blocks = sd_driver.write_blocks;
    g_orig_sync         = sd_driver.sync;
    g_wrapped_drv.write_block  = wrap_write_block;
    g_wrapped_drv.write_blocks = wrap_write_blocks;
    g_wrapped_drv.sync         = wrap_sync;
    ctx.driver = &g_wrapped_drv;

    if (zinf_format(&ctx) != STORAGE_OK) { uart_puts("[BM] ERROR format\n"); return; }
    if (zinf_open(&ctx) != STORAGE_OK)   { uart_puts("[BM] ERROR open\n"); return; }

    zinf_logger_t logger;
    zinf_logger_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.ctx            = &ctx;
    cfg.workspace      = g_workspace;
    cfg.workspace_size = sizeof(g_workspace);
    if (zinf_logger_init(&logger, &cfg) != STORAGE_OK) return;

    /* Batch 1: durably commit 2 env_t records */
    uint8_t ew[ZINF_TYPE_ENV_T_WIRE_SIZE];
    for (int i = 0; i < 2; i++) {
        env_t e = { .temp = 10.0f + (float)i, .humidity = 40.0f + (float)i };
        env_t_to_wire(ew, &e);
        zinf_timestamp_t ts = { .time_base = ZINF_TIME_BOOT_MS, .value = (uint64_t)(100 + i) };
        zinf_submit(&logger, ZINF_TYPE_ENV_T_ID, ew, sizeof(ew), &ts, NULL);
    }
    if (zinf_flush(&logger) != STORAGE_OK) { uart_puts("[BM] ERROR b1_flush\n"); return; }
    uart_puts("[BM] BATCH1_DURABLE next_seq=");
    uart_put_u64(ctx.next_seq);
    uart_puts("\n");

    /* Arm power cut during Batch 2 */
    g_cut_stage = stage;
    g_w_seen    = 0u;
    g_s_seen    = 0u;
    g_armed     = 1u;

    for (int i = 0; i < 3; i++) {
        env_t e = { .temp = 99.0f + (float)i, .humidity = 99.0f };
        env_t_to_wire(ew, &e);
        zinf_submit(&logger, ZINF_TYPE_ENV_T_ID, ew, sizeof(ew), NULL, NULL);
    }
    (void)zinf_flush(&logger);
    uart_puts("[BM] ERROR cut_not_triggered\n");
}

/* ---- Mode 4: Post-interruption reboot recovery & Batch 3 append ---- */
static void run_mode_recover_append(void) {
    zinf_ctx_t ctx;
    if (init_hardware_and_sd(&ctx) != 0) { uart_puts("[BM] ERROR sd_init\n"); return; }

    uint8_t rc = zinf_open(&ctx);
    if (rc != STORAGE_OK) {
        uart_puts("[BM] ERROR recover_open rc=");
        uart_put_u64(rc);
        uart_puts("\n");
        return;
    }
    uint64_t recovered_seq = ctx.next_seq;

    zinf_logger_t logger;
    zinf_logger_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.ctx            = &ctx;
    cfg.workspace      = g_workspace;
    cfg.workspace_size = sizeof(g_workspace);
    if (zinf_logger_init(&logger, &cfg) != STORAGE_OK) return;

    uint8_t iw[ZINF_TYPE_IMU_T_WIRE_SIZE];
    imu_t rec = { .ax = 77, .ay = -88, .az = 999, .status = 0x55u };
    imu_t_to_wire(iw, &rec);
    zinf_timestamp_t ts = { .time_base = ZINF_TIME_BOOT_MS, .value = 25u };
    zinf_submit(&logger, ZINF_TYPE_IMU_T_ID, iw, sizeof(iw), &ts, NULL);
    if (zinf_close(&logger) != STORAGE_OK) { uart_puts("[BM] ERROR recover_close\n"); return; }

    uart_puts("[BM] RECOVER_OK recovered_seq=");
    uart_put_u64(recovered_seq);
    uart_puts(" final_seq=");
    uart_put_u64(ctx.next_seq);
    uart_puts(" session=");
    uart_put_u64(ctx.boot_session);
    uart_puts("\n[BM] DONE\n");
}

int main(void) {
    uart_init();
    uint32_t mode  = MAILBOX_MODE;
    uint32_t param = MAILBOX_PARAM;
    uart_puts("[BM] BOOT mode=");
    uart_put_u64(mode);
    uart_puts(" param=");
    uart_put_u64(param);
    uart_puts("\n");

    if (mode == 1u)      run_mode_open_only();
    else if (mode == 2u) run_mode_format_and_write();
    else if (mode == 3u) run_mode_interrupt_stage(param);
    else if (mode == 4u) run_mode_recover_append();
    else                 uart_puts("[BM] UNKNOWN_MODE\n");

    for (;;) { __asm__ volatile("wfi"); }
    return 0;
}
