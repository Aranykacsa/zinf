#include "rp2350_spi_sd.h"
#include "driver.h"

#if defined(PICO_SDK_VERSION_MAJOR) || defined(LIB_PICO_STDLIB)
#include "hardware/spi.h"
#include "hardware/gpio.h"

static void rp2350_cs_set(spi_handle_t h, int active) {
    zinf_rp2350_spi_bus_t *bus = (zinf_rp2350_spi_bus_t *)h;
    gpio_put(bus->cfg.pin_cs, active ? 0 : 1);
}

static uint8_t rp2350_xfer(spi_handle_t h, uint8_t tx) {
    zinf_rp2350_spi_bus_t *bus = (zinf_rp2350_spi_bus_t *)h;
    uint8_t rx = 0xFFu;
    spi_write_read_blocking((spi_inst_t *)bus->cfg.spi_port, &tx, &rx, 1u);
    return rx;
}

static void rp2350_tx_buf(spi_handle_t h, const uint8_t *buf, size_t len) {
    zinf_rp2350_spi_bus_t *bus = (zinf_rp2350_spi_bus_t *)h;
    spi_write_blocking((spi_inst_t *)bus->cfg.spi_port, buf, len);
}

static void rp2350_rx_buf(spi_handle_t h, uint8_t *buf, size_t len) {
    zinf_rp2350_spi_bus_t *bus = (zinf_rp2350_spi_bus_t *)h;
    spi_read_blocking((spi_inst_t *)bus->cfg.spi_port, 0xFFu, buf, len);
}

static void rp2350_bus_lock(spi_handle_t h) {
    zinf_rp2350_spi_bus_t *bus = (zinf_rp2350_spi_bus_t *)h;
    if (bus->cfg.bus_lock) bus->cfg.bus_lock(bus->cfg.lock_ctx);
}

static void rp2350_bus_unlock(spi_handle_t h) {
    zinf_rp2350_spi_bus_t *bus = (zinf_rp2350_spi_bus_t *)h;
    if (bus->cfg.bus_unlock) bus->cfg.bus_unlock(bus->cfg.lock_ctx);
}

static void rp2350_set_speed(spi_handle_t h, uint32_t hz) {
    zinf_rp2350_spi_bus_t *bus = (zinf_rp2350_spi_bus_t *)h;
    uint32_t target = hz;
    if (hz > 1000000u && bus->cfg.run_baud_hz > 0u) target = bus->cfg.run_baud_hz;
    if (hz <= 400000u && bus->cfg.init_baud_hz > 0u) target = bus->cfg.init_baud_hz;
    spi_set_baudrate((spi_inst_t *)bus->cfg.spi_port, target);
}

static const sd_spi_ops_t g_rp2350_sd_ops = {
    .cs_set     = rp2350_cs_set,
    .xfer       = rp2350_xfer,
    .tx_buf     = rp2350_tx_buf,
    .rx_buf     = rp2350_rx_buf,
    .bus_lock   = rp2350_bus_lock,
    .bus_unlock = rp2350_bus_unlock,
    .set_speed  = rp2350_set_speed,
};

void zinf_rp2350_spi_init_cs(uint8_t pin_cs) {
    gpio_init(pin_cs);
    gpio_set_dir(pin_cs, GPIO_OUT);
    gpio_put(pin_cs, 1);
}

int zinf_rp2350_sd_init(zinf_rp2350_spi_bus_t *bus, const zinf_rp2350_spi_cfg_t *cfg) {
    if (!bus || !cfg || !cfg->spi_port) return DRIVER_ERR_PARAM;
    bus->cfg = *cfg;
    if (bus->cfg.init_baud_hz == 0u) bus->cfg.init_baud_hz = 400000u;
    if (bus->cfg.run_baud_hz == 0u)  bus->cfg.run_baud_hz  = 12000000u;

    spi_init((spi_inst_t *)bus->cfg.spi_port, bus->cfg.init_baud_hz);
    gpio_set_function(bus->cfg.pin_miso, GPIO_FUNC_SPI);
    gpio_set_function(bus->cfg.pin_mosi, GPIO_FUNC_SPI);
    gpio_set_function(bus->cfg.pin_sck,  GPIO_FUNC_SPI);
    gpio_pull_up(bus->cfg.pin_miso);
    zinf_rp2350_spi_init_cs(bus->cfg.pin_cs);

    sd_driver_init_spi(bus, &g_rp2350_sd_ops);
    return DRIVER_OK;
}

void zinf_rp2350_spi_transfer_device(zinf_rp2350_spi_bus_t *bus, uint8_t sensor_cs_pin,
                                     const uint8_t *tx, uint8_t *rx, size_t len) {
    if (!bus || !bus->cfg.spi_port) return;
    if (bus->cfg.bus_lock) bus->cfg.bus_lock(bus->cfg.lock_ctx);

    gpio_put(bus->cfg.pin_cs, 1);
    gpio_put(sensor_cs_pin, 0);
    if (tx && rx) {
        spi_write_read_blocking((spi_inst_t *)bus->cfg.spi_port, tx, rx, len);
    } else if (tx) {
        spi_write_blocking((spi_inst_t *)bus->cfg.spi_port, tx, len);
    } else if (rx) {
        spi_read_blocking((spi_inst_t *)bus->cfg.spi_port, 0xFFu, rx, len);
    }
    gpio_put(sensor_cs_pin, 1);

    if (bus->cfg.bus_unlock) bus->cfg.bus_unlock(bus->cfg.lock_ctx);
}
#else
/* Host-compilation stub when Pico SDK headers are absent */
void zinf_rp2350_spi_init_cs(uint8_t pin_cs) { (void)pin_cs; }
int zinf_rp2350_sd_init(zinf_rp2350_spi_bus_t *bus, const zinf_rp2350_spi_cfg_t *cfg) {
    (void)bus; (void)cfg;
    return DRIVER_ERR_INIT;
}
void zinf_rp2350_spi_transfer_device(zinf_rp2350_spi_bus_t *bus, uint8_t sensor_cs_pin,
                                     const uint8_t *tx, uint8_t *rx, size_t len) {
    (void)bus; (void)sensor_cs_pin; (void)tx; (void)rx; (void)len;
}
#endif
