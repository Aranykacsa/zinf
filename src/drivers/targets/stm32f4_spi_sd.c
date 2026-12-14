#include "stm32f4_spi_sd.h"
#include "driver.h"

#include <stdint.h>
#include <stddef.h>

/* STM32F4 register definitions (no external HAL dependency) */
#define REG32(addr)      (*(volatile uint32_t *)(uintptr_t)(addr))
#define RCC_BASE         0x40023800u
#define RCC_AHB1ENR      REG32(RCC_BASE + 0x30u)
#define RCC_APB1ENR      REG32(RCC_BASE + 0x40u)
#define RCC_APB2ENR      REG32(RCC_BASE + 0x44u)

#define GPIOA_BASE       0x40020000u
#define GPIO_STRIDE      0x00000400u

#define GPIO_MODER(b)    REG32((b) + 0x00u)
#define GPIO_OTYPER(b)   REG32((b) + 0x04u)
#define GPIO_OSPEEDR(b)  REG32((b) + 0x08u)
#define GPIO_PUPDR(b)    REG32((b) + 0x0Cu)
#define GPIO_BSRR(b)     REG32((b) + 0x18u)
#define GPIO_AFRL(b)     REG32((b) + 0x20u)
#define GPIO_AFRH(b)     REG32((b) + 0x24u)

#define SPI_CR1(b)       REG32((b) + 0x00u)
#define SPI_SR(b)        REG32((b) + 0x08u)
#define SPI_DR(b)        REG32((b) + 0x0Cu)

#define SPI_CR1_MSTR     (1u << 2)
#define SPI_CR1_BR_MASK  (7u << 3)
#define SPI_CR1_SPE      (1u << 6)
#define SPI_CR1_SSI      (1u << 8)
#define SPI_CR1_SSM      (1u << 9)

#define SPI_SR_RXNE      (1u << 0)
#define SPI_SR_TXE       (1u << 1)
#define SPI_SR_BSY       (1u << 7)

static inline uint32_t gpio_base_of(uint8_t port) {
    return GPIOA_BASE + (uint32_t)port * GPIO_STRIDE;
}

static void gpio_enable_clock(uint8_t port) {
    if (port <= ZINF_STM32F4_GPIOE) {
        RCC_AHB1ENR |= (1u << port);
        (void)RCC_AHB1ENR;
    }
}

static void gpio_config_af(uint8_t port, uint8_t pin, uint8_t af) {
    gpio_enable_clock(port);
    uint32_t base = gpio_base_of(port);
    uint32_t shift2 = (uint32_t)pin * 2u;

    GPIO_MODER(base)   = (GPIO_MODER(base)   & ~(3u << shift2)) | (2u << shift2); /* AF */
    GPIO_OTYPER(base)  &= ~(1u << pin);                                           /* push-pull */
    GPIO_OSPEEDR(base) = (GPIO_OSPEEDR(base) & ~(3u << shift2)) | (2u << shift2); /* high speed */
    GPIO_PUPDR(base)   = (GPIO_PUPDR(base)   & ~(3u << shift2)) | (1u << shift2); /* pull-up (helps MISO) */

    if (pin < 8u) {
        uint32_t s4 = (uint32_t)pin * 4u;
        GPIO_AFRL(base) = (GPIO_AFRL(base) & ~(0xFu << s4)) | ((uint32_t)(af & 0xFu) << s4);
    } else {
        uint32_t s4 = (uint32_t)(pin - 8u) * 4u;
        GPIO_AFRH(base) = (GPIO_AFRH(base) & ~(0xFu << s4)) | ((uint32_t)(af & 0xFu) << s4);
    }
}

static inline void gpio_write_pin(uint8_t port, uint8_t pin, int high) {
    uint32_t base = gpio_base_of(port);
    if (high) {
        GPIO_BSRR(base) = (1u << pin);
    } else {
        GPIO_BSRR(base) = (1u << (pin + 16u));
    }
}

void zinf_stm32f4_spi_init_cs(uint8_t port, uint8_t pin) {
    gpio_enable_clock(port);
    uint32_t base = gpio_base_of(port);
    uint32_t shift2 = (uint32_t)pin * 2u;

    gpio_write_pin(port, pin, 1); /* Deassert CS (high) before enabling output */
    GPIO_MODER(base)   = (GPIO_MODER(base)   & ~(3u << shift2)) | (1u << shift2); /* Output */
    GPIO_OTYPER(base)  &= ~(1u << pin);
    GPIO_OSPEEDR(base) = (GPIO_OSPEEDR(base) & ~(3u << shift2)) | (2u << shift2);
    GPIO_PUPDR(base)   &= ~(3u << shift2);
}

static uint32_t compute_br_bits(uint32_t apb_hz, uint32_t target_hz) {
    if (apb_hz == 0u) apb_hz = 16000000u;
    if (target_hz == 0u) target_hz = 400000u;
    for (uint32_t div_exp = 0u; div_exp < 7u; div_exp++) {
        uint32_t div = 2u << div_exp;
        if (apb_hz / div <= target_hz) return (div_exp << 3);
    }
    return (7u << 3); /* /256 */
}

static void stm32f4_spi_set_speed(spi_handle_t h, uint32_t hz) {
    zinf_stm32f4_spi_bus_t *bus = (zinf_stm32f4_spi_bus_t *)h;
    uint32_t spi = bus->cfg.spi_base;
    uint32_t br  = compute_br_bits(bus->cfg.apb_clock_hz, hz);

    while (SPI_SR(spi) & SPI_SR_BSY) {}
    SPI_CR1(spi) &= ~SPI_CR1_SPE;
    SPI_CR1(spi) = (SPI_CR1(spi) & ~SPI_CR1_BR_MASK) | br;
    SPI_CR1(spi) |= SPI_CR1_SPE;
    bus->current_br = br;
}

static void stm32f4_cs_set(spi_handle_t h, int active) {
    zinf_stm32f4_spi_bus_t *bus = (zinf_stm32f4_spi_bus_t *)h;
    gpio_write_pin(bus->cfg.cs_port, bus->cfg.cs_pin, active ? 0 : 1);
}

static uint8_t stm32f4_xfer_raw(uint32_t spi, uint8_t tx) {
    while ((SPI_SR(spi) & SPI_SR_TXE) == 0u) {}
    SPI_DR(spi) = (uint32_t)tx;
    while ((SPI_SR(spi) & SPI_SR_RXNE) == 0u) {}
    return (uint8_t)(SPI_DR(spi) & 0xFFu);
}

static uint8_t stm32f4_xfer(spi_handle_t h, uint8_t tx) {
    zinf_stm32f4_spi_bus_t *bus = (zinf_stm32f4_spi_bus_t *)h;
    return stm32f4_xfer_raw(bus->cfg.spi_base, tx);
}

static void stm32f4_tx_buf(spi_handle_t h, const uint8_t *buf, size_t len) {
    zinf_stm32f4_spi_bus_t *bus = (zinf_stm32f4_spi_bus_t *)h;
    uint32_t spi = bus->cfg.spi_base;
    for (size_t i = 0; i < len; i++) {
        (void)stm32f4_xfer_raw(spi, buf[i]);
    }
}

static void stm32f4_rx_buf(spi_handle_t h, uint8_t *buf, size_t len) {
    zinf_stm32f4_spi_bus_t *bus = (zinf_stm32f4_spi_bus_t *)h;
    uint32_t spi = bus->cfg.spi_base;
    for (size_t i = 0; i < len; i++) {
        buf[i] = stm32f4_xfer_raw(spi, 0xFFu);
    }
}

static void stm32f4_bus_lock(spi_handle_t h) {
    zinf_stm32f4_spi_bus_t *bus = (zinf_stm32f4_spi_bus_t *)h;
    if (bus->cfg.bus_lock) bus->cfg.bus_lock(bus->cfg.lock_ctx);
}

static void stm32f4_bus_unlock(spi_handle_t h) {
    zinf_stm32f4_spi_bus_t *bus = (zinf_stm32f4_spi_bus_t *)h;
    if (bus->cfg.bus_unlock) bus->cfg.bus_unlock(bus->cfg.lock_ctx);
}

static const sd_spi_ops_t g_stm32f4_sd_ops = {
    .cs_set     = stm32f4_cs_set,
    .xfer       = stm32f4_xfer,
    .tx_buf     = stm32f4_tx_buf,
    .rx_buf     = stm32f4_rx_buf,
    .bus_lock   = stm32f4_bus_lock,
    .bus_unlock = stm32f4_bus_unlock,
    .set_speed  = stm32f4_spi_set_speed,
};

int zinf_stm32f4_sd_init(zinf_stm32f4_spi_bus_t *bus, const zinf_stm32f4_spi_cfg_t *cfg) {
    if (!bus || !cfg || cfg->spi_base == 0u) return DRIVER_ERR_PARAM;

    bus->cfg = *cfg;

    /* Enable SPI peripheral clock */
    if (cfg->spi_base == ZINF_STM32F4_SPI1_BASE) {
        RCC_APB2ENR |= (1u << 12);
        (void)RCC_APB2ENR;
    } else if (cfg->spi_base == ZINF_STM32F4_SPI2_BASE) {
        RCC_APB1ENR |= (1u << 14);
        (void)RCC_APB1ENR;
    } else if (cfg->spi_base == ZINF_STM32F4_SPI3_BASE) {
        RCC_APB1ENR |= (1u << 15);
        (void)RCC_APB1ENR;
    } else {
        return DRIVER_ERR_PARAM;
    }

    /* Configure SCK, MISO, MOSI alternate functions and CS GPIO */
    gpio_config_af(cfg->sck_port,  cfg->sck_pin,  cfg->spi_af);
    gpio_config_af(cfg->miso_port, cfg->miso_pin, cfg->spi_af);
    gpio_config_af(cfg->mosi_port, cfg->mosi_pin, cfg->spi_af);
    zinf_stm32f4_spi_init_cs(cfg->cs_port, cfg->cs_pin);

    /* Configure SPI master, 8-bit, mode 0 (CPOL=0, CPHA=0), software NSS */
    uint32_t spi = cfg->spi_base;
    uint32_t br  = compute_br_bits(cfg->apb_clock_hz, 400000u);
    SPI_CR1(spi) = 0u;
    SPI_CR1(spi) = SPI_CR1_MSTR | SPI_CR1_SSM | SPI_CR1_SSI | br | SPI_CR1_SPE;
    bus->current_br = br;

    sd_driver_init_spi(bus, &g_stm32f4_sd_ops);
    return DRIVER_OK;
}

void zinf_stm32f4_spi_transfer_device(zinf_stm32f4_spi_bus_t *bus,
                                      uint8_t sensor_cs_port, uint8_t sensor_cs_pin,
                                      const uint8_t *tx, uint8_t *rx, size_t len) {
    if (!bus) return;
    if (bus->cfg.bus_lock) bus->cfg.bus_lock(bus->cfg.lock_ctx);

    /* Ensure SD CS stays deasserted while talking to the shared-bus sensor */
    gpio_write_pin(bus->cfg.cs_port, bus->cfg.cs_pin, 1);
    gpio_write_pin(sensor_cs_port, sensor_cs_pin, 0);

    for (size_t i = 0; i < len; i++) {
        uint8_t out = tx ? tx[i] : 0xFFu;
        uint8_t in  = stm32f4_xfer_raw(bus->cfg.spi_base, out);
        if (rx) rx[i] = in;
    }

    gpio_write_pin(sensor_cs_port, sensor_cs_pin, 1);
    if (bus->cfg.bus_unlock) bus->cfg.bus_unlock(bus->cfg.lock_ctx);
}
