#pragma once
#include <stdint.h>
#include <stddef.h>
#include "sd_driver.h"

/* =========================================================================
 * Pin-configurable bare-metal STM32F4 SPI SD card driver
 *
 * Zero vendor HAL dependencies — operates directly on STM32F4 RCC, GPIO,
 * and SPI peripheral registers. Supports sharing the SPI bus with sensors
 * through optional bus_lock/bus_unlock callbacks and the companion
 * zinf_stm32f4_spi_transfer_device() helper.
 * ========================================================================= */

/* Standard STM32F4 peripheral base addresses */
#define ZINF_STM32F4_SPI1_BASE   0x40013000u
#define ZINF_STM32F4_SPI2_BASE   0x40003800u
#define ZINF_STM32F4_SPI3_BASE   0x40003C00u

/* GPIO port indices (0 = GPIOA .. 4 = GPIOE) */
#define ZINF_STM32F4_GPIOA       0u
#define ZINF_STM32F4_GPIOB       1u
#define ZINF_STM32F4_GPIOC       2u
#define ZINF_STM32F4_GPIOD       3u
#define ZINF_STM32F4_GPIOE       4u

typedef struct {
    uint32_t spi_base;       /* ZINF_STM32F4_SPI1_BASE / SPI2_BASE / SPI3_BASE */
    uint32_t apb_clock_hz;   /* APB clock feeding the SPI peripheral (e.g. 16000000) */
    uint8_t  spi_af;         /* Alternate function number (5 for SPI1/2, 6 for SPI3) */

    uint8_t  sck_port;       /* GPIO port index (0=A..4=E) */
    uint8_t  sck_pin;        /* Pin number 0..15 */
    uint8_t  miso_port;
    uint8_t  miso_pin;
    uint8_t  mosi_port;
    uint8_t  mosi_pin;

    uint8_t  cs_port;        /* SD card chip-select GPIO port (active low) */
    uint8_t  cs_pin;         /* SD card chip-select pin 0..15 */

    /* Optional shared-bus callbacks (NULL if SD is sole SPI device) */
    void (*bus_lock)(void *lock_ctx);
    void (*bus_unlock)(void *lock_ctx);
    void *lock_ctx;
} zinf_stm32f4_spi_cfg_t;

typedef struct {
    zinf_stm32f4_spi_cfg_t cfg;
    uint32_t               current_br;
} zinf_stm32f4_spi_bus_t;

/* Configure GPIO pins and SPI peripheral for the SD card, and bind sd_driver.
 * Call before setup_storage() / sd_driver.init(&sd_driver). */
int zinf_stm32f4_sd_init(zinf_stm32f4_spi_bus_t *bus, const zinf_stm32f4_spi_cfg_t *cfg);

/* Configure an additional chip-select GPIO pin (output high, inactive) for a
 * sensor sharing the same SPI peripheral. */
void zinf_stm32f4_spi_init_cs(uint8_t port, uint8_t pin);

/* Perform a full-duplex SPI transaction with a sensor sharing the SD card's
 * SPI bus. Acquires bus_lock, asserts sensor CS (active low), exchanges `len`
 * bytes (tx or rx may be NULL), deasserts sensor CS, and releases bus_unlock. */
void zinf_stm32f4_spi_transfer_device(zinf_stm32f4_spi_bus_t *bus,
                                      uint8_t sensor_cs_port, uint8_t sensor_cs_pin,
                                      const uint8_t *tx, uint8_t *rx, size_t len);
