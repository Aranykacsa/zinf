#pragma once
#include <stdint.h>
#include <stddef.h>
#include "sd_driver.h"

/* =========================================================================
 * Pin-configurable RP2350 / Raspberry Pi Pico 2 SPI SD card driver
 *
 * Uses the Pico SDK (hardware/spi.h, hardware/gpio.h) when compiled in a
 * Pico SDK project. Supports sharing the SPI bus with sensors through
 * optional bus_lock/bus_unlock callbacks and zinf_rp2350_spi_transfer_device().
 * ========================================================================= */

typedef struct {
    void    *spi_port;      /* spi0 or spi1 (cast to spi_inst_t * internally) */
    uint8_t  pin_miso;
    uint8_t  pin_mosi;
    uint8_t  pin_sck;
    uint8_t  pin_cs;        /* Active-low SD card CS pin */
    uint32_t init_baud_hz;  /* Default 400000 (<= 400 kHz per SD spec) */
    uint32_t run_baud_hz;   /* Default 12000000 (up to 25 MHz) */

    void (*bus_lock)(void *lock_ctx);
    void (*bus_unlock)(void *lock_ctx);
    void *lock_ctx;
} zinf_rp2350_spi_cfg_t;

typedef struct {
    zinf_rp2350_spi_cfg_t cfg;
} zinf_rp2350_spi_bus_t;

int  zinf_rp2350_sd_init(zinf_rp2350_spi_bus_t *bus, const zinf_rp2350_spi_cfg_t *cfg);
void zinf_rp2350_spi_init_cs(uint8_t pin_cs);
void zinf_rp2350_spi_transfer_device(zinf_rp2350_spi_bus_t *bus, uint8_t sensor_cs_pin,
                                     const uint8_t *tx, uint8_t *rx, size_t len);
