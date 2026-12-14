#define _GNU_SOURCE

#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdlib.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <string.h>

#ifdef __linux__
#include <linux/fs.h>
#endif

#include "linux_driver.h"
#include "driver.h"

#define SECTOR_SIZE_DEFAULT 512u
#define MIN_ALIGN_BYTES     4096u  /* Safe alignment for 4Kn SSDs, NVMe, and page-aligned O_DIRECT */

/* ------------------- Helper ------------------- */

static void *alloc_aligned(size_t size, size_t align) {
    void *p = NULL;
    if (align < sizeof(void *)) align = sizeof(void *);
    if (posix_memalign(&p, align, size) != 0) return NULL;
    return p;
}

/* ------------------- Single read ------------------------ */

static int linux_read(driver_t *self, uint64_t lba, uint8_t *buf)
{
    linux_driver_ctx_t *ctx = (linux_driver_ctx_t *)self->ctx;
    if (!ctx || ctx->fd < 0 || !buf) return DRIVER_ERR_IO;
    if (self->total_sectors > 0u && lba >= self->total_sectors) return DRIVER_ERR_IO;

    uint64_t byte_off = lba * (uint64_t)self->sector_size;
    /* Handle 4Kn block devices whose logical sector size exceeds ZINF sector_size
       by performing an aligned read of io_align bytes and slicing the target sector. */
    if (ctx->io_align > self->sector_size) {
        uint64_t aligned_off = (byte_off / ctx->io_align) * ctx->io_align;
        size_t   within      = (size_t)(byte_off - aligned_off);
        ssize_t  rc          = pread(ctx->fd, ctx->bounce, ctx->io_align, (off_t)aligned_off);
        if (rc != (ssize_t)ctx->io_align) {
            perror("[linux_driver] pread");
            return DRIVER_ERR_IO;
        }
        memcpy(buf, ctx->bounce + within, self->sector_size);
        return DRIVER_OK;
    }

    ssize_t rc = pread(ctx->fd, ctx->bounce, self->sector_size, (off_t)byte_off);
    if (rc != (ssize_t)self->sector_size) {
        perror("[linux_driver] pread");
        return DRIVER_ERR_IO;
    }

    memcpy(buf, ctx->bounce, self->sector_size);
    return DRIVER_OK;
}

/* ------------------- Single write ------------------------ */

static int linux_write(driver_t *self, uint64_t lba, const uint8_t *buf)
{
    linux_driver_ctx_t *ctx = (linux_driver_ctx_t *)self->ctx;
    if (!ctx || ctx->fd < 0 || !buf) return DRIVER_ERR_IO;
    if (self->total_sectors > 0u && lba >= self->total_sectors) return DRIVER_ERR_IO;

    uint64_t byte_off = lba * (uint64_t)self->sector_size;
    if (ctx->io_align > self->sector_size) {
        /* Read-modify-write for native 4Kn SSDs when ZINF logical sector_size < io_align */
        uint64_t aligned_off = (byte_off / ctx->io_align) * ctx->io_align;
        size_t   within      = (size_t)(byte_off - aligned_off);
        ssize_t  rrc         = pread(ctx->fd, ctx->bounce, ctx->io_align, (off_t)aligned_off);
        if (rrc != (ssize_t)ctx->io_align) {
            perror("[linux_driver] pread(rmw)");
            return DRIVER_ERR_IO;
        }
        memcpy(ctx->bounce + within, buf, self->sector_size);
        ssize_t wrc = pwrite(ctx->fd, ctx->bounce, ctx->io_align, (off_t)aligned_off);
        if (wrc != (ssize_t)ctx->io_align) {
            perror("[linux_driver] pwrite(rmw)");
            return DRIVER_ERR_IO;
        }
        return DRIVER_OK;
    }

    memcpy(ctx->bounce, buf, self->sector_size);
    ssize_t rc = pwrite(ctx->fd, ctx->bounce, self->sector_size, (off_t)byte_off);
    if (rc != (ssize_t)self->sector_size) {
        perror("[linux_driver] pwrite");
        return DRIVER_ERR_IO;
    }

    return DRIVER_OK;
}

/* ------------------- Sync barrier ---------------------- */

static int linux_sync(driver_t *self)
{
    linux_driver_ctx_t *ctx = (linux_driver_ctx_t *)self->ctx;
    if (!ctx || ctx->fd < 0) return DRIVER_ERR_IO;
    if (fsync(ctx->fd) != 0) {
        perror("[linux_driver] fsync");
        return DRIVER_ERR_IO;
    }
    return DRIVER_OK;
}

/* ------------------- Init / Deinit ---------------------- */

static int linux_init(driver_t *self)
{
    linux_driver_ctx_t *ctx = (linux_driver_ctx_t *)self->ctx;
    if (!ctx || !ctx->path) return DRIVER_ERR_INIT;

    if (self->sector_size == 0u) self->sector_size = SECTOR_SIZE_DEFAULT;

    if (ctx->fd >= 0) {
        close(ctx->fd);
        ctx->fd = -1;
    }
    if (ctx->bounce) {
        free(ctx->bounce);
        ctx->bounce = NULL;
    }

    int flags = O_RDWR | (ctx->use_direct ? O_DIRECT : 0);
    ctx->direct_active = ctx->use_direct;
    ctx->fd = open(ctx->path, flags);
    if (ctx->fd < 0 && ctx->use_direct && (errno == EINVAL || errno == EOPNOTSUPP)) {
        /* Fallback for filesystems that reject O_DIRECT (e.g., tmpfs/overlayfs) */
        ctx->direct_active = false;
        ctx->fd = open(ctx->path, O_RDWR);
    }
    if (ctx->fd < 0) {
        perror("[linux_driver] open");
        return DRIVER_ERR_INIT;
    }

    /* Query logical block size on real block devices (loopback, RPi4 SD/USB, SATA/NVMe SSD) */
    uint32_t logical_ss = self->sector_size;
#ifdef BLKSSZGET
    int blk_ss = 0;
    if (ioctl(ctx->fd, BLKSSZGET, &blk_ss) == 0 && blk_ss >= 512) {
        logical_ss = (uint32_t)blk_ss;
    }
#endif
    ctx->io_align = (logical_ss > self->sector_size) ? logical_ss : self->sector_size;

    size_t alloc_align = (ctx->io_align > MIN_ALIGN_BYTES) ? ctx->io_align : MIN_ALIGN_BYTES;
    ctx->bounce_size = (ctx->io_align > self->sector_size) ? ctx->io_align : self->sector_size;
    if (ctx->bounce_size < MIN_ALIGN_BYTES) ctx->bounce_size = MIN_ALIGN_BYTES;

    ctx->bounce = (uint8_t *)alloc_aligned(ctx->bounce_size, alloc_align);
    if (!ctx->bounce) {
        fprintf(stderr, "[linux_driver] cannot allocate aligned bounce buffer\n");
        close(ctx->fd);
        ctx->fd = -1;
        return DRIVER_ERR_INIT;
    }

    uint64_t bytes = 0;
#ifdef BLKGETSIZE64
    if (ioctl(ctx->fd, BLKGETSIZE64, &bytes) == 0 && bytes > 0) {
        self->total_size_bytes = bytes;
        self->total_sectors    = bytes / self->sector_size;
    } else
#endif
    {
        off_t sz = lseek(ctx->fd, 0, SEEK_END);
        if (sz > 0) {
            self->total_size_bytes = (uint64_t)sz;
            self->total_sectors    = (uint64_t)sz / self->sector_size;
        } else {
            self->total_size_bytes = 0u;
            self->total_sectors    = 0u;
        }
    }

    return DRIVER_OK;
}

static void linux_deinit(driver_t *self)
{
    linux_driver_ctx_t *ctx = (linux_driver_ctx_t *)self->ctx;
    if (!ctx) return;

    if (ctx->fd >= 0) {
        close(ctx->fd);
        ctx->fd = -1;
    }
    if (ctx->bounce) {
        free(ctx->bounce);
        ctx->bounce = NULL;
    }

    fprintf(stderr, "[linux_driver] Closed %s\n", ctx->path ? ctx->path : "(null)");
}

/* ------------------- Instance & Global driver ---------------------- */

int linux_driver_init_instance(driver_t *drv, linux_driver_ctx_t *ctx, const linux_driver_cfg_t *cfg)
{
    if (!drv || !ctx || !cfg || !cfg->path) return DRIVER_ERR_PARAM;

    memset(ctx, 0, sizeof(*ctx));
    ctx->fd         = -1;
    ctx->path       = cfg->path;
    ctx->use_direct = cfg->use_direct;

    memset(drv, 0, sizeof(*drv));
    drv->name         = "linux_raw";
    drv->sector_size  = cfg->sector_size ? cfg->sector_size : SECTOR_SIZE_DEFAULT;
    drv->ctx          = ctx;
    drv->init         = linux_init;
    drv->deinit       = linux_deinit;
    drv->read_block   = linux_read;
    drv->write_block  = linux_write;
    drv->read_blocks  = NULL;
    drv->write_blocks = NULL;
    drv->sync         = linux_sync;
    return DRIVER_OK;
}

static linux_driver_ctx_t g_linux_ctx = {
    .fd            = -1,
    .path          = "/dev/loop0",
    .bounce        = NULL,
    .bounce_size   = 0u,
    .io_align      = SECTOR_SIZE_DEFAULT,
    .use_direct    = true,
    .direct_active = false
};

void linux_driver_set_path(const char *path) {
    g_linux_ctx.path = path;
}

driver_t linux_driver = {
    .name          = "linux_raw",
    .sector_size   = SECTOR_SIZE_DEFAULT,
    .ctx           = &g_linux_ctx,
    .init          = linux_init,
    .read_block    = linux_read,
    .write_block   = linux_write,
    .read_blocks   = NULL,
    .write_blocks  = NULL,
    .sync          = linux_sync,
    .deinit        = linux_deinit
};
