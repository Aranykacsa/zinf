#pragma once
#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/spi.h>
#include <zephyr/drivers/gpio.h>

#include "zinf.h"
#include "sd_driver.h"

/* =========================================================================
 * ZINF Zephyr RTOS Integration
 *
 * Preconfigured SPI SD card driver (with shared SPI bus support) and
 * multi-threaded / ISR-safe asynchronous logger backed by a dedicated
 * Zephyr worker thread.
 *
 * Resource budget: the application supplies the RAM workspace buffer and
 * configures worker stack/priority via Kconfig (CONFIG_ZINF_WORKER_*).
 * ========================================================================= */

#ifdef CONFIG_ZINF_SD_SPI

typedef struct {
    const struct device      *spi_dev;
    struct spi_config         spi_cfg_init;
    struct spi_config         spi_cfg_run;
    const struct spi_config  *active_cfg;
    struct gpio_dt_spec       cs_gpio;
    struct k_mutex           *bus_mutex; /* Optional mutex shared with SPI sensors on same bus */
} zinf_zephyr_sd_bus_t;

/* Initialize a Zephyr SPI SD bus and bind `sd_driver`.
 * `cs_gpio` is driven manually (active-low) so SD commands hold CS across
 * command, payload, and busy-wait cycles. `bus_mutex` may be shared with any
 * sensor sharing `spi_dev` (pass NULL if exclusive). */
int zinf_zephyr_sd_init(zinf_zephyr_sd_bus_t *bus,
                        const struct device *spi_dev,
                        const struct gpio_dt_spec *cs_gpio,
                        uint32_t run_freq_hz,
                        struct k_mutex *bus_mutex);

/* Convenience helper to perform an SPI transaction with a sensor sharing the
 * same SPI controller and bus_mutex as the ZINF SD card. */
int zinf_zephyr_spi_transfer_sensor(zinf_zephyr_sd_bus_t *bus,
                                    const struct gpio_dt_spec *sensor_cs,
                                    const uint8_t *tx, uint8_t *rx, size_t len);

/* Preconfigured devicetree initializer macro for a board overlay defining an
 * spi bus and `cs-gpios` (e.g. a node with `zinf_sd_cs` GPIO spec). */
#define ZINF_ZEPHYR_SD_INIT_DT_CS(bus_ptr, spi_node, cs_gpio_spec, freq_hz, mutex_ptr) \
    zinf_zephyr_sd_init((bus_ptr), DEVICE_DT_GET(spi_node), (cs_gpio_spec), (freq_hz), (mutex_ptr))

#endif /* CONFIG_ZINF_SD_SPI */

#ifdef CONFIG_ZINF_ASYNC_WORKER

typedef struct {
    zinf_logger_t        logger;
    struct k_mutex       io_mutex;
    struct k_mutex       wait_mutex;
    struct k_condvar     wait_cond;
    struct k_sem         work_sem;
    struct k_thread      worker_thread;
    k_tid_t              worker_tid;
    zinf_complete_cb_t   user_cb;
    void                *user_cb_ctx;
    volatile uint8_t     stop_requested;
    K_KERNEL_STACK_MEMBER(worker_stack, CONFIG_ZINF_WORKER_STACK_SIZE);
} zinf_zephyr_logger_t;

/* Initialize the multi-threaded Zephyr logger and start its background worker
 * thread. Multiple Zephyr threads and ISRs may call zinf_submit(&zlog->logger, ...)
 * and zinf_flush(&zlog->logger) concurrently. */
uint8_t zinf_zephyr_logger_init(zinf_zephyr_logger_t *zlog,
                                zinf_ctx_t *ctx,
                                void *workspace,
                                size_t workspace_size,
                                zinf_complete_cb_t on_complete,
                                void *complete_ctx);

/* Orderly shutdown: stop accepting submissions, drain all accepted batches to
 * durable storage, stop and join the worker thread. */
uint8_t zinf_zephyr_logger_close(zinf_zephyr_logger_t *zlog);

#endif /* CONFIG_ZINF_ASYNC_WORKER */
