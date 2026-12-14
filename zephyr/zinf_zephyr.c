#include "zinf_zephyr.h"
#include <string.h>

/* =========================================================================
 * Zephyr SPI SD card backend (shared SPI bus capable)
 * ========================================================================= */

#ifdef CONFIG_ZINF_SD_SPI

static void z_sd_bus_lock(spi_handle_t h) {
    zinf_zephyr_sd_bus_t *bus = (zinf_zephyr_sd_bus_t *)h;
    if (bus->bus_mutex) {
        k_mutex_lock(bus->bus_mutex, K_FOREVER);
    }
}

static void z_sd_bus_unlock(spi_handle_t h) {
    zinf_zephyr_sd_bus_t *bus = (zinf_zephyr_sd_bus_t *)h;
    if (bus->bus_mutex) {
        k_mutex_unlock(bus->bus_mutex);
    }
}

static void z_sd_cs_set(spi_handle_t h, int active) {
    zinf_zephyr_sd_bus_t *bus = (zinf_zephyr_sd_bus_t *)h;
    gpio_pin_set_dt(&bus->cs_gpio, active ? 1 : 0);
}

static uint8_t z_sd_xfer(spi_handle_t h, uint8_t tx) {
    zinf_zephyr_sd_bus_t *bus = (zinf_zephyr_sd_bus_t *)h;
    uint8_t rx = 0xFFu;
    struct spi_buf tx_b = { .buf = &tx, .len = 1u };
    struct spi_buf rx_b = { .buf = &rx, .len = 1u };
    struct spi_buf_set tx_set = { .buffers = &tx_b, .count = 1u };
    struct spi_buf_set rx_set = { .buffers = &rx_b, .count = 1u };
    (void)spi_transceive(bus->spi_dev, bus->active_cfg, &tx_set, &rx_set);
    return rx;
}

static void z_sd_tx_buf(spi_handle_t h, const uint8_t *buf, size_t len) {
    zinf_zephyr_sd_bus_t *bus = (zinf_zephyr_sd_bus_t *)h;
    struct spi_buf tx_b = { .buf = (void *)buf, .len = len };
    struct spi_buf_set tx_set = { .buffers = &tx_b, .count = 1u };
    (void)spi_write(bus->spi_dev, bus->active_cfg, &tx_set);
}

static void z_sd_rx_buf(spi_handle_t h, uint8_t *buf, size_t len) {
    zinf_zephyr_sd_bus_t *bus = (zinf_zephyr_sd_bus_t *)h;
    /* Transmit 0xFF bytes while receiving into buf (required by SD SPI spec) */
    uint8_t ff[64];
    memset(ff, 0xFF, sizeof(ff));
    size_t off = 0u;
    while (off < len) {
        size_t chunk = (len - off < sizeof(ff)) ? (len - off) : sizeof(ff);
        struct spi_buf tx_b = { .buf = ff, .len = chunk };
        struct spi_buf rx_b = { .buf = buf + off, .len = chunk };
        struct spi_buf_set tx_set = { .buffers = &tx_b, .count = 1u };
        struct spi_buf_set rx_set = { .buffers = &rx_b, .count = 1u };
        (void)spi_transceive(bus->spi_dev, bus->active_cfg, &tx_set, &rx_set);
        off += chunk;
    }
}

static void z_sd_set_speed(spi_handle_t h, uint32_t hz) {
    zinf_zephyr_sd_bus_t *bus = (zinf_zephyr_sd_bus_t *)h;
    bus->active_cfg = (hz <= 400000u) ? &bus->spi_cfg_init : &bus->spi_cfg_run;
}

static const sd_spi_ops_t g_zephyr_sd_ops = {
    .cs_set     = z_sd_cs_set,
    .xfer       = z_sd_xfer,
    .tx_buf     = z_sd_tx_buf,
    .rx_buf     = z_sd_rx_buf,
    .bus_lock   = z_sd_bus_lock,
    .bus_unlock = z_sd_bus_unlock,
    .set_speed  = z_sd_set_speed,
};

int zinf_zephyr_sd_init(zinf_zephyr_sd_bus_t *bus,
                        const struct device *spi_dev,
                        const struct gpio_dt_spec *cs_gpio,
                        uint32_t run_freq_hz,
                        struct k_mutex *bus_mutex) {
    if (!bus || !spi_dev || !cs_gpio) return DRIVER_ERR_PARAM;
    if (!device_is_ready(spi_dev) || !gpio_is_ready_dt(cs_gpio)) return DRIVER_ERR_INIT;

    memset(bus, 0, sizeof(*bus));
    bus->spi_dev   = spi_dev;
    bus->cs_gpio   = *cs_gpio;
    bus->bus_mutex = bus_mutex;

    bus->spi_cfg_init.frequency = 400000u;
    bus->spi_cfg_init.operation = SPI_WORD_SET(8) | SPI_TRANSFER_MSB | SPI_OP_MODE_MASTER | SPI_HOLD_ON_CS;
    bus->spi_cfg_init.slave     = 0u;

    bus->spi_cfg_run            = bus->spi_cfg_init;
    bus->spi_cfg_run.frequency  = run_freq_hz ? run_freq_hz : 4000000u;
    bus->active_cfg             = &bus->spi_cfg_init;

    if (gpio_pin_configure_dt(&bus->cs_gpio, GPIO_OUTPUT_INACTIVE) != 0)
        return DRIVER_ERR_INIT;

    sd_driver_init_spi(bus, &g_zephyr_sd_ops);
    return DRIVER_OK;
}

int zinf_zephyr_spi_transfer_sensor(zinf_zephyr_sd_bus_t *bus,
                                    const struct gpio_dt_spec *sensor_cs,
                                    const uint8_t *tx, uint8_t *rx, size_t len) {
    if (!bus || !sensor_cs || len == 0u) return DRIVER_ERR_PARAM;
    if (bus->bus_mutex) k_mutex_lock(bus->bus_mutex, K_FOREVER);

    /* Ensure SD CS is deasserted, assert sensor CS */
    gpio_pin_set_dt(&bus->cs_gpio, 0);
    gpio_pin_set_dt(sensor_cs, 1);

    struct spi_buf tx_b = { .buf = (void *)tx, .len = len };
    struct spi_buf rx_b = { .buf = (void *)rx, .len = len };
    struct spi_buf_set tx_set = { .buffers = tx ? &tx_b : NULL, .count = tx ? 1u : 0u };
    struct spi_buf_set rx_set = { .buffers = rx ? &rx_b : NULL, .count = rx ? 1u : 0u };
    int rc = spi_transceive(bus->spi_dev, bus->active_cfg,
                            tx ? &tx_set : NULL,
                            rx ? &rx_set : NULL);

    gpio_pin_set_dt(sensor_cs, 0);
    if (bus->bus_mutex) k_mutex_unlock(bus->bus_mutex);
    return (rc == 0) ? DRIVER_OK : DRIVER_ERR_IO;
}

#endif /* CONFIG_ZINF_SD_SPI */

/* =========================================================================
 * Multi-threaded / ISR-safe Zephyr async worker
 * ========================================================================= */

#ifdef CONFIG_ZINF_ASYNC_WORKER

static uint32_t z_irq_lock(void *ctx) {
    (void)ctx;
    return (uint32_t)irq_lock();
}

static void z_irq_unlock(void *ctx, uint32_t key) {
    (void)ctx;
    irq_unlock((unsigned int)key);
}

static void z_io_lock(void *ctx) {
    zinf_zephyr_logger_t *zlog = (zinf_zephyr_logger_t *)ctx;
    k_mutex_lock(&zlog->io_mutex, K_FOREVER);
}

static void z_io_unlock(void *ctx) {
    zinf_zephyr_logger_t *zlog = (zinf_zephyr_logger_t *)ctx;
    k_mutex_unlock(&zlog->io_mutex);
}

static void z_notify_work(void *ctx) {
    zinf_zephyr_logger_t *zlog = (zinf_zephyr_logger_t *)ctx;
    k_sem_give(&zlog->work_sem);
}

static void z_wait_batch(void *ctx, zinf_batch_id_t target) {
    zinf_zephyr_logger_t *zlog = (zinf_zephyr_logger_t *)ctx;
    k_mutex_lock(&zlog->wait_mutex, K_FOREVER);
    for (;;) {
        zinf_batch_result_t res;
        if (zinf_batch_status(&zlog->logger, target, &res) != STORAGE_OK ||
            res.state != (uint8_t)ZINF_BATCH_PENDING) {
            break;
        }
        k_condvar_wait(&zlog->wait_cond, &zlog->wait_mutex, K_MSEC(50));
    }
    k_mutex_unlock(&zlog->wait_mutex);
}

static void z_internal_complete(const zinf_batch_result_t *res, void *ctx) {
    zinf_zephyr_logger_t *zlog = (zinf_zephyr_logger_t *)ctx;
    k_mutex_lock(&zlog->wait_mutex, K_FOREVER);
    k_condvar_broadcast(&zlog->wait_cond);
    k_mutex_unlock(&zlog->wait_mutex);

    if (zlog->user_cb) {
        zlog->user_cb(res, zlog->user_cb_ctx);
    }
}

static void z_worker_entry(void *p1, void *p2, void *p3) {
    (void)p2; (void)p3;
    zinf_zephyr_logger_t *zlog = (zinf_zephyr_logger_t *)p1;

    for (;;) {
        while (zinf_has_work(&zlog->logger)) {
            zinf_process(&zlog->logger);
        }
        if (zlog->stop_requested) {
            break;
        }
        k_sem_take(&zlog->work_sem, K_MSEC(50));
    }
}

uint8_t zinf_zephyr_logger_init(zinf_zephyr_logger_t *zlog,
                                zinf_ctx_t *ctx,
                                void *workspace,
                                size_t workspace_size,
                                zinf_complete_cb_t on_complete,
                                void *complete_ctx) {
    if (!zlog || !ctx || !workspace) return STORAGE_ERR_PARAM;

    memset(zlog, 0, sizeof(*zlog));
    k_mutex_init(&zlog->io_mutex);
    k_mutex_init(&zlog->wait_mutex);
    k_condvar_init(&zlog->wait_cond);
    k_sem_init(&zlog->work_sem, 0, 1);

    zlog->user_cb        = on_complete;
    zlog->user_cb_ctx    = complete_ctx;
    zlog->stop_requested = 0u;

    zinf_logger_cfg_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.ctx                 = ctx;
    cfg.workspace           = workspace;
    cfg.workspace_size      = workspace_size;
    cfg.on_complete         = z_internal_complete;
    cfg.complete_ctx        = zlog;
    cfg.lock_ops.irq_lock   = z_irq_lock;
    cfg.lock_ops.irq_unlock = z_irq_unlock;
    cfg.lock_ops.io_lock    = z_io_lock;
    cfg.lock_ops.io_unlock  = z_io_unlock;
    cfg.lock_ops.notify_work = z_notify_work;
    cfg.lock_ops.wait_batch = z_wait_batch;
    cfg.lock_ops.lock_ctx   = zlog;

    uint8_t rc = zinf_logger_init(&zlog->logger, &cfg);
    if (rc != STORAGE_OK) return rc;

    zlog->worker_tid = k_thread_create(
        &zlog->worker_thread,
        zlog->worker_stack,
        K_KERNEL_STACK_SIZEOF(zlog->worker_stack),
        z_worker_entry,
        zlog, NULL, NULL,
        CONFIG_ZINF_WORKER_PRIORITY, 0, K_NO_WAIT);
    return STORAGE_OK;
}

uint8_t zinf_zephyr_logger_close(zinf_zephyr_logger_t *zlog) {
    if (!zlog) return STORAGE_ERR_PARAM;
    uint8_t rc = zinf_close(&zlog->logger);
    zlog->stop_requested = 1u;
    k_sem_give(&zlog->work_sem);
    if (zlog->worker_tid) {
        k_thread_join(&zlog->worker_thread, K_FOREVER);
        zlog->worker_tid = NULL;
    }
    return rc;
}

#endif /* CONFIG_ZINF_ASYNC_WORKER */
