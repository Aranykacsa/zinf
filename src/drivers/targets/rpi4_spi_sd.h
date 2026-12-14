#pragma once
#include <stdint.h>
#include <stddef.h>
#include "sd_driver.h"

/* =========================================================================
 * Pin-configurable Raspberry Pi 4 Linux userspace SPI SD card driver
 *
 * Uses Linux /dev/spidevX.Y (SPI_NO_CS so SD multi-frame transactions keep
 * CS asserted across command + data + busy-wait) and Linux GPIO character
 * device (/dev/gpiochip0, BCM pin number) for active-low CS control.
 *
 * For direct block devices on Raspberry Pi 4 (/dev/mmcblk*, USB storage),
 * Linux loopback devices (/dev/loop*), or SATA/NVMe SSDs (/dev/sd*, /dev/nvme*),
 * use linux_driver / linux_driver_init_instance() from linux_driver.h instead.
 * ========================================================================= */

typedef struct {
    const char *spidev_path;   /* e.g. "/dev/spidev0.0" */
    const char *gpiochip_path; /* e.g. "/dev/gpiochip0" (NULL = default "/dev/gpiochip0") */
    uint32_t    cs_gpio_line;  /* BCM GPIO line number for SD CS (e.g. 8 for CE0, 25 custom) */
    uint32_t    init_baud_hz;  /* Default 400000 */
    uint32_t    run_baud_hz;   /* Default 10000000 */

    /* Optional shared-bus lock hooks (e.g. pthread_mutex) when sharing spidev with sensors */
    void (*bus_lock)(void *lock_ctx);
    void (*bus_unlock)(void *lock_ctx);
    void *lock_ctx;
} zinf_rpi4_spi_cfg_t;

typedef struct {
    zinf_rpi4_spi_cfg_t cfg;
    int                 spi_fd;
    int                 cs_line_fd;
    uint32_t            speed_hz;
} zinf_rpi4_spi_bus_t;

/* Open spidev + GPIO CS line and bind sd_driver. */
int  zinf_rpi4_sd_init(zinf_rpi4_spi_bus_t *bus, const zinf_rpi4_spi_cfg_t *cfg);
void zinf_rpi4_sd_deinit(zinf_rpi4_spi_bus_t *bus);

/* Perform a full-duplex transfer on the same SPI bus with a sensor using its
 * own Linux GPIO line handle fd (opened with GPIOHANDLE_REQUEST_OUTPUT). */
int  zinf_rpi4_spi_transfer_device(zinf_rpi4_spi_bus_t *bus, int sensor_cs_line_fd,
                                   const uint8_t *tx, uint8_t *rx, size_t len);
