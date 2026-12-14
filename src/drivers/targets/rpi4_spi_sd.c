#include "rpi4_spi_sd.h"
#include "driver.h"

#ifdef __linux__
#include <fcntl.h>
#include <unistd.h>
#include <string.h>
#include <sys/ioctl.h>
#include <linux/spi/spidev.h>
#include <linux/gpio.h>

static void gpio_set_line(int line_fd, uint8_t value) {
    if (line_fd < 0) return;
    struct gpiohandle_data data;
    memset(&data, 0, sizeof(data));
    data.values[0] = value ? 1u : 0u;
    (void)ioctl(line_fd, GPIOHANDLE_SET_LINE_VALUES_IOCTL, &data);
}

static void rpi4_cs_set(spi_handle_t h, int active) {
    zinf_rpi4_spi_bus_t *bus = (zinf_rpi4_spi_bus_t *)h;
    gpio_set_line(bus->cs_line_fd, active ? 0u : 1u);
}

static void rpi4_xfer_raw(zinf_rpi4_spi_bus_t *bus, const uint8_t *tx, uint8_t *rx, size_t len) {
    if (bus->spi_fd < 0 || len == 0u) return;
    struct spi_ioc_transfer tr;
    memset(&tr, 0, sizeof(tr));
    tr.tx_buf        = (uint64_t)(uintptr_t)tx;
    tr.rx_buf        = (uint64_t)(uintptr_t)rx;
    tr.len           = (uint32_t)len;
    tr.speed_hz      = bus->speed_hz;
    tr.bits_per_word = 8u;
    (void)ioctl(bus->spi_fd, SPI_IOC_MESSAGE(1), &tr);
}

static uint8_t rpi4_xfer(spi_handle_t h, uint8_t tx) {
    zinf_rpi4_spi_bus_t *bus = (zinf_rpi4_spi_bus_t *)h;
    uint8_t rx = 0xFFu;
    rpi4_xfer_raw(bus, &tx, &rx, 1u);
    return rx;
}

static void rpi4_tx_buf(spi_handle_t h, const uint8_t *buf, size_t len) {
    zinf_rpi4_spi_bus_t *bus = (zinf_rpi4_spi_bus_t *)h;
    rpi4_xfer_raw(bus, buf, NULL, len);
}

static void rpi4_rx_buf(spi_handle_t h, uint8_t *buf, size_t len) {
    zinf_rpi4_spi_bus_t *bus = (zinf_rpi4_spi_bus_t *)h;
    uint8_t dummy[512];
    memset(dummy, 0xFF, sizeof(dummy));
    size_t offset = 0u;
    while (offset < len) {
        size_t chunk = (len - offset < sizeof(dummy)) ? (len - offset) : sizeof(dummy);
        rpi4_xfer_raw(bus, dummy, buf + offset, chunk);
        offset += chunk;
    }
}

static void rpi4_bus_lock(spi_handle_t h) {
    zinf_rpi4_spi_bus_t *bus = (zinf_rpi4_spi_bus_t *)h;
    if (bus->cfg.bus_lock) bus->cfg.bus_lock(bus->cfg.lock_ctx);
}

static void rpi4_bus_unlock(spi_handle_t h) {
    zinf_rpi4_spi_bus_t *bus = (zinf_rpi4_spi_bus_t *)h;
    if (bus->cfg.bus_unlock) bus->cfg.bus_unlock(bus->cfg.lock_ctx);
}

static void rpi4_set_speed(spi_handle_t h, uint32_t hz) {
    zinf_rpi4_spi_bus_t *bus = (zinf_rpi4_spi_bus_t *)h;
    uint32_t target = hz;
    if (hz > 1000000u && bus->cfg.run_baud_hz > 0u) target = bus->cfg.run_baud_hz;
    if (hz <= 400000u && bus->cfg.init_baud_hz > 0u) target = bus->cfg.init_baud_hz;
    bus->speed_hz = target;
    if (bus->spi_fd >= 0) {
        (void)ioctl(bus->spi_fd, SPI_IOC_WR_MAX_SPEED_HZ, &bus->speed_hz);
    }
}

static const sd_spi_ops_t g_rpi4_sd_ops = {
    .cs_set     = rpi4_cs_set,
    .xfer       = rpi4_xfer,
    .tx_buf     = rpi4_tx_buf,
    .rx_buf     = rpi4_rx_buf,
    .bus_lock   = rpi4_bus_lock,
    .bus_unlock = rpi4_bus_unlock,
    .set_speed  = rpi4_set_speed,
};

int zinf_rpi4_sd_init(zinf_rpi4_spi_bus_t *bus, const zinf_rpi4_spi_cfg_t *cfg) {
    if (!bus || !cfg || !cfg->spidev_path) return DRIVER_ERR_PARAM;

    memset(bus, 0, sizeof(*bus));
    bus->cfg        = *cfg;
    bus->spi_fd     = -1;
    bus->cs_line_fd = -1;
    bus->speed_hz   = cfg->init_baud_hz ? cfg->init_baud_hz : 400000u;
    if (bus->cfg.run_baud_hz == 0u) bus->cfg.run_baud_hz = 10000000u;

    bus->spi_fd = open(cfg->spidev_path, O_RDWR);
    if (bus->spi_fd < 0) return DRIVER_ERR_INIT;

    uint32_t mode = SPI_MODE_0 | SPI_NO_CS;
    uint8_t  bits = 8u;
    if (ioctl(bus->spi_fd, SPI_IOC_WR_MODE32, &mode) < 0) {
        uint8_t mode8 = SPI_MODE_0;
        (void)ioctl(bus->spi_fd, SPI_IOC_WR_MODE, &mode8);
    }
    (void)ioctl(bus->spi_fd, SPI_IOC_WR_BITS_PER_WORD, &bits);
    (void)ioctl(bus->spi_fd, SPI_IOC_WR_MAX_SPEED_HZ, &bus->speed_hz);

    const char *chip_path = cfg->gpiochip_path ? cfg->gpiochip_path : "/dev/gpiochip0";
    int chip_fd = open(chip_path, O_RDONLY);
    if (chip_fd < 0) {
        close(bus->spi_fd);
        bus->spi_fd = -1;
        return DRIVER_ERR_INIT;
    }

    struct gpiohandle_request req;
    memset(&req, 0, sizeof(req));
    req.lineoffsets[0]    = cfg->cs_gpio_line;
    req.flags             = GPIOHANDLE_REQUEST_OUTPUT;
    req.default_values[0] = 1u; /* Deasserted (high) */
    req.lines             = 1u;
    memcpy(req.consumer_label, "zinf-sd-cs", 11u);

    int rc = ioctl(chip_fd, GPIO_GET_LINEHANDLE_IOCTL, &req);
    close(chip_fd);
    if (rc < 0) {
        close(bus->spi_fd);
        bus->spi_fd = -1;
        return DRIVER_ERR_INIT;
    }

    bus->cs_line_fd = req.fd;
    sd_driver_init_spi(bus, &g_rpi4_sd_ops);
    return DRIVER_OK;
}

void zinf_rpi4_sd_deinit(zinf_rpi4_spi_bus_t *bus) {
    if (!bus) return;
    if (bus->cs_line_fd >= 0) {
        gpio_set_line(bus->cs_line_fd, 1u);
        close(bus->cs_line_fd);
        bus->cs_line_fd = -1;
    }
    if (bus->spi_fd >= 0) {
        close(bus->spi_fd);
        bus->spi_fd = -1;
    }
}

int zinf_rpi4_spi_transfer_device(zinf_rpi4_spi_bus_t *bus, int sensor_cs_line_fd,
                                  const uint8_t *tx, uint8_t *rx, size_t len) {
    if (!bus || bus->spi_fd < 0 || sensor_cs_line_fd < 0) return DRIVER_ERR_PARAM;
    if (bus->cfg.bus_lock) bus->cfg.bus_lock(bus->cfg.lock_ctx);

    gpio_set_line(bus->cs_line_fd, 1u);
    gpio_set_line(sensor_cs_line_fd, 0u);
    rpi4_xfer_raw(bus, tx, rx, len);
    gpio_set_line(sensor_cs_line_fd, 1u);

    if (bus->cfg.bus_unlock) bus->cfg.bus_unlock(bus->cfg.lock_ctx);
    return DRIVER_OK;
}
#else
int zinf_rpi4_sd_init(zinf_rpi4_spi_bus_t *bus, const zinf_rpi4_spi_cfg_t *cfg) {
    (void)bus; (void)cfg; return DRIVER_ERR_INIT;
}
void zinf_rpi4_sd_deinit(zinf_rpi4_spi_bus_t *bus) { (void)bus; }
int zinf_rpi4_spi_transfer_device(zinf_rpi4_spi_bus_t *bus, int sensor_cs_line_fd,
                                  const uint8_t *tx, uint8_t *rx, size_t len) {
    (void)bus; (void)sensor_cs_line_fd; (void)tx; (void)rx; (void)len;
    return DRIVER_ERR_INIT;
}
#endif
