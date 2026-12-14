#include "ram_driver.h"
#include "driver.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint8_t *data;         /* volatile view seen by reads/writes */
    uint8_t *durable;      /* last synced image (when cache_mode != 0) */
    uint64_t size;
    int      cache_mode;
    uint32_t write_count;
    uint32_t sync_count;
    uint32_t fail_write_at;     /* 1-based write index to fail (0 = disabled) */
    uint32_t fail_write_torn;   /* bytes to copy before failing write */
    uint32_t fail_sync_at;      /* 1-based sync index to fail (0 = disabled) */
    int      fail_sync_after;   /* 1 = flush volatile->durable before returning error */
    int      power_cut;         /* latched after fault until reset_faults / power_loss */
} ram_ctx_t;

static int ram_init(driver_t *self) {
    ram_ctx_t *ctx = (ram_ctx_t *)self->ctx;
    if (ctx->data)    { free(ctx->data);    ctx->data = NULL; }
    if (ctx->durable) { free(ctx->durable); ctx->durable = NULL; }

    size_t total_bytes = (size_t)self->total_sectors * (size_t)self->sector_size;
    ctx->data    = (uint8_t *)calloc(1u, total_bytes);
    ctx->durable = (uint8_t *)calloc(1u, total_bytes);
    if (!ctx->data || !ctx->durable) {
        free(ctx->data);    ctx->data = NULL;
        free(ctx->durable); ctx->durable = NULL;
        return DRIVER_ERR_INIT;
    }

    ctx->size             = (uint64_t)total_bytes;
    ctx->write_count      = 0u;
    ctx->sync_count       = 0u;
    ctx->power_cut        = 0;
    self->total_size_bytes = ctx->size;
    return DRIVER_OK;
}

static void ram_deinit(driver_t *self) {
    ram_ctx_t *ctx = (ram_ctx_t *)self->ctx;
    if (ctx->data)    { free(ctx->data);    ctx->data = NULL; }
    if (ctx->durable) { free(ctx->durable); ctx->durable = NULL; }
    ctx->size = 0u;
}

static int ram_read(driver_t *self, uint64_t lba, uint8_t *buf) {
    ram_ctx_t *ctx = (ram_ctx_t *)self->ctx;
    if (!ctx->data || lba >= self->total_sectors) return DRIVER_ERR_IO;
    memcpy(buf, ctx->data + (lba * self->sector_size), self->sector_size);
    return DRIVER_OK;
}

static int ram_write(driver_t *self, uint64_t lba, const uint8_t *buf) {
    ram_ctx_t *ctx = (ram_ctx_t *)self->ctx;
    if (!ctx->data || lba >= self->total_sectors) return DRIVER_ERR_IO;
    if (ctx->power_cut) return DRIVER_ERR_IO;

    ctx->write_count++;
    uint64_t byte_off = lba * self->sector_size;

    if (ctx->fail_write_at > 0u && ctx->write_count == ctx->fail_write_at) {
        uint32_t torn = ctx->fail_write_torn;
        if (torn > self->sector_size) torn = self->sector_size;
        if (torn > 0u) {
            memcpy(ctx->data + byte_off, buf, torn);
            /* Torn sector may partially reach durable media during power cut */
            memcpy(ctx->durable + byte_off, buf, torn);
        }
        ctx->power_cut = 1;
        return DRIVER_ERR_IO;
    }

    memcpy(ctx->data + byte_off, buf, self->sector_size);
    if (!ctx->cache_mode) {
        memcpy(ctx->durable + byte_off, buf, self->sector_size);
    }
    return DRIVER_OK;
}

static int ram_sync(driver_t *self) {
    ram_ctx_t *ctx = (ram_ctx_t *)self->ctx;
    if (!ctx->data || !ctx->durable) return DRIVER_ERR_IO;
    if (ctx->power_cut) return DRIVER_ERR_IO;

    ctx->sync_count++;
    if (ctx->fail_sync_at > 0u && ctx->sync_count == ctx->fail_sync_at) {
        if (ctx->fail_sync_after) {
            memcpy(ctx->durable, ctx->data, (size_t)ctx->size);
        }
        ctx->power_cut = 1;
        return DRIVER_ERR_IO;
    }

    memcpy(ctx->durable, ctx->data, (size_t)ctx->size);
    return DRIVER_OK;
}

static ram_ctx_t g_ram_ctx = {0};

driver_t ram_driver = {
    .name          = "ram_mock",
    .sector_size   = 512,
    .total_sectors = 65536,
    .ctx           = &g_ram_ctx,
    .init          = ram_init,
    .deinit        = ram_deinit,
    .read_block    = ram_read,
    .write_block   = ram_write,
    .read_blocks   = NULL,
    .write_blocks  = NULL,
    .sync          = ram_sync
};

void ram_driver_set_capacity(uint64_t sectors) {
    ram_driver.total_sectors = sectors;
}

void ram_driver_corrupt(uint64_t lba, uint32_t offset, uint8_t val) {
    ram_ctx_t *ctx = (ram_ctx_t *)ram_driver.ctx;
    if (ctx->data && lba < ram_driver.total_sectors && offset < ram_driver.sector_size) {
        uint64_t pos = lba * ram_driver.sector_size + offset;
        ctx->data[pos] = val;
        if (ctx->durable) ctx->durable[pos] = val;
    }
}

void ram_driver_drop_buffer(void) {
    ram_ctx_t *ctx = (ram_ctx_t *)ram_driver.ctx;
    if (ctx->data)    memset(ctx->data, 0, (size_t)ctx->size);
    if (ctx->durable) memset(ctx->durable, 0, (size_t)ctx->size);
}

void ram_driver_set_cache_mode(int enabled) {
    ram_ctx_t *ctx = (ram_ctx_t *)ram_driver.ctx;
    ctx->cache_mode = enabled ? 1 : 0;
    if (!enabled && ctx->data && ctx->durable) {
        memcpy(ctx->durable, ctx->data, (size_t)ctx->size);
    }
}

void ram_driver_reset_faults(void) {
    ram_ctx_t *ctx = (ram_ctx_t *)ram_driver.ctx;
    ctx->write_count     = 0u;
    ctx->sync_count      = 0u;
    ctx->fail_write_at   = 0u;
    ctx->fail_write_torn = 0u;
    ctx->fail_sync_at    = 0u;
    ctx->fail_sync_after = 0;
    ctx->power_cut       = 0;
}

void ram_driver_fail_on_write(uint32_t write_num_1based, uint32_t torn_bytes) {
    ram_ctx_t *ctx = (ram_ctx_t *)ram_driver.ctx;
    ctx->fail_write_at   = write_num_1based;
    ctx->fail_write_torn = torn_bytes;
}

void ram_driver_fail_on_sync(uint32_t sync_num_1based, int flush_before_fail) {
    ram_ctx_t *ctx = (ram_ctx_t *)ram_driver.ctx;
    ctx->fail_sync_at    = sync_num_1based;
    ctx->fail_sync_after = flush_before_fail ? 1 : 0;
}

void ram_driver_power_loss(void) {
    ram_ctx_t *ctx = (ram_ctx_t *)ram_driver.ctx;
    if (ctx->data && ctx->durable) {
        memcpy(ctx->data, ctx->durable, (size_t)ctx->size);
    }
    ctx->power_cut       = 0;
    ctx->fail_write_at   = 0u;
    ctx->fail_write_torn = 0u;
    ctx->fail_sync_at    = 0u;
    ctx->fail_sync_after = 0;
}

uint32_t ram_driver_write_count(void) {
    return ((ram_ctx_t *)ram_driver.ctx)->write_count;
}

uint32_t ram_driver_sync_count(void) {
    return ((ram_ctx_t *)ram_driver.ctx)->sync_count;
}

const uint8_t *ram_driver_raw_data(size_t *out_len) {
    ram_ctx_t *ctx = (ram_ctx_t *)ram_driver.ctx;
    if (out_len) *out_len = (size_t)ctx->size;
    return ctx->data;
}

void ram_driver_load_raw(const uint8_t *src, size_t len) {
    ram_ctx_t *ctx = (ram_ctx_t *)ram_driver.ctx;
    if (!ctx->data || !ctx->durable || !src) return;
    size_t copy_len = (len < (size_t)ctx->size) ? len : (size_t)ctx->size;
    memcpy(ctx->data, src, copy_len);
    memcpy(ctx->durable, src, copy_len);
}
