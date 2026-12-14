#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "driver.h"

/* Optional configuration for Linux block devices, loopback devices,
   Raspberry Pi 4 block storage (/dev/mmcblk*, /dev/sd*), and SSDs (/dev/nvme*, /dev/sd*). */
typedef struct {
    const char *path;       /* Device or image path (e.g. "/dev/loop0", "/dev/nvme0n1p1") */
    uint32_t    sector_size;/* Logical ZINF sector size (0 = default 512) */
    bool        use_direct; /* Try O_DIRECT first (falls back to buffered+fsync on EINVAL) */
} linux_driver_cfg_t;

typedef struct {
    int         fd;
    const char *path;
    uint8_t    *bounce;     /* Aligned I/O buffer (at least 4096-byte aligned for SSDs) */
    size_t      bounce_size;
    uint32_t    io_align;   /* Required alignment (512 or 4096 for 4Kn SSDs) */
    bool        use_direct;
    bool        direct_active;
} linux_driver_ctx_t;

/* Override the block device path on the global linux_driver before calling setup_storage().
   Default is "/dev/loop0". */
void linux_driver_set_path(const char *path);

/* Configure a caller-owned driver_t + linux_driver_ctx_t instance (no globals). */
int linux_driver_init_instance(driver_t *drv, linux_driver_ctx_t *ctx, const linux_driver_cfg_t *cfg);

extern driver_t linux_driver;
