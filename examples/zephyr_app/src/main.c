/* Multi-threaded Zephyr RTOS example sharing SPI1 between SD card and sensor.
 * Opens an existing Format v5 ZINF image (e.g. written earlier by bare-metal
 * firmware), spawns two concurrent producer threads writing distinct record
 * types (env_t and imu_t) with UTC, boot-relative, and absent timestamps,
 * reads the shared-bus SPI sensor concurrently, flushes, and closes cleanly. */
#include <zephyr/kernel.h>
#include <zephyr/sys/printk.h>
#include <string.h>
#include "zinf_zephyr.h"

static uint8_t g_workspace[2048];
static zinf_ctx_t g_ctx;
static struct k_mutex g_spi_bus_mutex;
static zinf_zephyr_sd_bus_t g_sd_bus;
static zinf_zephyr_logger_t g_zlog;

static const struct gpio_dt_spec g_sd_cs =
    GPIO_DT_SPEC_GET(DT_ALIAS(zinf_sd_cs), gpios);
static const struct gpio_dt_spec g_sensor_cs =
    GPIO_DT_SPEC_GET(DT_ALIAS(zinf_sensor_cs), gpios);

static K_SEM_DEFINE(g_producers_done, 0, 2);
static volatile uint32_t g_completed_batches = 0u;
static volatile uint32_t g_failed_batches = 0u;

static void on_complete(const zinf_batch_result_t *res, void *ctx) {
    (void)ctx;
    if (res->state == ZINF_BATCH_COMMITTED) {
        g_completed_batches++;
    } else {
        g_failed_batches++;
    }
}

static void env_producer(void *p1, void *p2, void *p3) {
    (void)p1; (void)p2; (void)p3;
    for (int i = 0; i < 4; i++) {
        /* Read 2 bytes from shared-bus SPI sensor while ZINF may be writing SD */
        uint8_t tx[2] = { 0x80u, 0x00u };
        uint8_t rx[2] = { 0u, 0u };
        (void)zinf_zephyr_spi_transfer_sensor(&g_sd_bus, &g_sensor_cs, tx, rx, sizeof(tx));

        env_t sample = {
            .temp     = 30.0f + (float)i * 0.5f,
            .humidity = 50.0f + (float)i * 1.25f,
        };
        uint8_t wire[ZINF_TYPE_ENV_T_WIRE_SIZE];
        env_t_to_wire(wire, &sample);

        zinf_timestamp_t ts;
        const zinf_timestamp_t *ts_ptr = NULL;
        if (i == 0) {
            ts.time_base = ZINF_TIME_BOOT_MS;
            ts.value     = 50u; /* Distinct Zephyr boot session! */
            ts_ptr       = &ts;
        } else if (i == 1) {
            ts.time_base = ZINF_TIME_UTC_MS;
            ts.value     = 1797170500000ULL;
            ts_ptr       = &ts;
        } else if (i == 2) {
            ts.time_base = ZINF_TIME_BOOT_US;
            ts.value     = 125500u;
            ts_ptr       = &ts;
        } else {
            /* i == 3: intentionally absent timestamp */
            ts_ptr = NULL;
        }

        while (zinf_submit(&g_zlog.logger, ZINF_TYPE_ENV_T_ID,
                           wire, sizeof(wire), ts_ptr, NULL) == STORAGE_ERR_QUEUE_FULL) {
            k_sleep(K_MSEC(5));
        }
        k_sleep(K_MSEC(5));
    }
    k_sem_give(&g_producers_done);
}

static void imu_producer(void *p1, void *p2, void *p3) {
    (void)p1; (void)p2; (void)p3;
    for (int i = 0; i < 4; i++) {
        imu_t sample = {
            .ax     = (int16_t)(100 + i * 10),
            .ay     = (int16_t)(-50 - i * 5),
            .az     = (int16_t)(980 + i),
            .status = (uint16_t)(0x20u + i),
        };
        if (i == 3) {
            /* Explicit all-zero measurement preserved in Format v5 */
            memset(&sample, 0, sizeof(sample));
        }
        uint8_t wire[ZINF_TYPE_IMU_T_WIRE_SIZE];
        imu_t_to_wire(wire, &sample);

        zinf_timestamp_t ts;
        const zinf_timestamp_t *ts_ptr = NULL;
        if (i == 0) {
            ts.time_base = ZINF_TIME_BOOT_MS;
            ts.value     = 65u;
            ts_ptr       = &ts;
        } else if (i == 1) {
            ts.time_base = ZINF_TIME_UTC_US;
            ts.value     = 1797170500250750ULL;
            ts_ptr       = &ts;
        } else if (i == 2) {
            ts.time_base = ZINF_TIME_NONE;
            ts.value     = 0u;
            ts_ptr       = NULL;
        } else {
            ts.time_base = ZINF_TIME_BOOT_MS;
            ts.value     = 180u;
            ts_ptr       = &ts;
        }

        while (zinf_submit(&g_zlog.logger, ZINF_TYPE_IMU_T_ID,
                           wire, sizeof(wire), ts_ptr, NULL) == STORAGE_ERR_QUEUE_FULL) {
            k_sleep(K_MSEC(5));
        }
        k_sleep(K_MSEC(5));
    }
    k_sem_give(&g_producers_done);
}

K_THREAD_STACK_DEFINE(g_env_stack, 1024);
K_THREAD_STACK_DEFINE(g_imu_stack, 1024);
static struct k_thread g_env_thread;
static struct k_thread g_imu_thread;

int main(void) {
    printk("[ZEPHYR] ZINF start\n");
    k_mutex_init(&g_spi_bus_mutex);

    if (!gpio_is_ready_dt(&g_sensor_cs) ||
        gpio_pin_configure_dt(&g_sensor_cs, GPIO_OUTPUT_INACTIVE) != 0) {
        printk("[ZEPHYR] ERROR sensor CS init\n");
        return -1;
    }

    int drc = ZINF_ZEPHYR_SD_INIT_DT_CS(&g_sd_bus, DT_NODELABEL(spi1), &g_sd_cs,
                                        4000000u, &g_spi_bus_mutex);
    if (drc != DRIVER_OK) {
        printk("[ZEPHYR] ERROR sd bus init rc=%d\n", drc);
        return -1;
    }

    memset(&g_ctx, 0, sizeof(g_ctx));
    g_ctx.driver = &sd_driver;
    if (setup_storage(&g_ctx) != STORAGE_OK) {
        printk("[ZEPHYR] ERROR sd init\n");
        return -1;
    }

    uint8_t rc = zinf_open(&g_ctx);
    if (rc != STORAGE_OK) {
        printk("[ZEPHYR] ERROR zinf_open rc=%u\n", rc);
        return -1;
    }
    printk("[ZEPHYR] OPEN OK session=%u last=%llu next_seq=%llu sectors=%llu\n",
           g_ctx.boot_session,
           (unsigned long long)g_ctx.last_sector,
           (unsigned long long)g_ctx.next_seq,
           (unsigned long long)sd_driver.total_sectors);

    rc = zinf_zephyr_logger_init(&g_zlog, &g_ctx, g_workspace, sizeof(g_workspace),
                                 on_complete, NULL);
    if (rc != STORAGE_OK) {
        printk("[ZEPHYR] ERROR logger init rc=%u\n", rc);
        return -1;
    }

    k_thread_create(&g_env_thread, g_env_stack, K_THREAD_STACK_SIZEOF(g_env_stack),
                    env_producer, NULL, NULL, NULL, 6, 0, K_NO_WAIT);
    k_thread_create(&g_imu_thread, g_imu_stack, K_THREAD_STACK_SIZEOF(g_imu_stack),
                    imu_producer, NULL, NULL, NULL, 6, 0, K_NO_WAIT);

    k_sem_take(&g_producers_done, K_FOREVER);
    k_sem_take(&g_producers_done, K_FOREVER);

    rc = zinf_zephyr_logger_close(&g_zlog);
    printk("[ZEPHYR] DONE rc=%u session=%u last=%llu next_seq=%llu completed=%u failed=%u\n",
           rc, g_ctx.boot_session,
           (unsigned long long)g_ctx.last_sector,
           (unsigned long long)g_ctx.next_seq,
           g_completed_batches, g_failed_batches);
    return 0;
}
