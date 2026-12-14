/* zinf_studio_helpers.c
 * Thin C helpers called from Rust to avoid exposing zinf_ctx_t field layout
 * through the FFI boundary. */
#include "config.h"
#include "driver.h"
#include "api.h"
#include "linux_driver.h"

extern zinf_ctx_t *zinf_ctx;

void zinf_studio_use_linux_driver(void) {
    zinf_ctx->driver = &linux_driver;
}

/* Recompute mirror_offset from driver->total_sectors (used for legacy v4 images
 * or before formatting a new image). For Format v5 images, zinf_open_readonly()
 * restores the exact on-disk mirror_count, metadata_sectors, and mirror_offset
 * directly from the verified checkpoint sector. */
void zinf_studio_fix_mirror_offset(void) {
    uint64_t total = zinf_ctx->driver->total_sectors;
    if (total < 4u) return;
    uint8_t  mc     = (zinf_ctx->mirror_count > 0u) ? zinf_ctx->mirror_count : 2u;
    uint8_t  meta   = (zinf_ctx->metadata_sectors >= 2u) ? zinf_ctx->metadata_sectors : 2u;
    uint64_t usable = (total > meta) ? (total - meta) : 0u;
    uint64_t offset = (mc > 0u) ? (usable / mc) : 8u;
    if (offset < 8u) offset = 8u;
    zinf_ctx->raid_offset   = offset;
    zinf_ctx->mirror_offset = offset;
}

void zinf_studio_apply_yaml_geometry(uint8_t mirror_count, uint8_t metadata_sectors) {
    if (mirror_count > 0u && mirror_count <= MAX_MIRRORS) {
        zinf_ctx->mirror_count = mirror_count;
    }
    if (metadata_sectors >= 2u) {
        zinf_ctx->metadata_sectors = metadata_sectors;
    }
    zinf_studio_fix_mirror_offset();
}

uint8_t zinf_studio_open_readonly(void) {
    uint8_t rc = zinf_open_readonly(zinf_ctx);
    if (rc == STORAGE_OK && zinf_ctx->format_version == META_FORMAT_VER_V4) {
        /* Legacy v4 does not store mirror_offset on disk — compute from image size */
        zinf_studio_fix_mirror_offset();
    }
    return rc;
}

uint16_t zinf_studio_format_version(void) {
    return zinf_ctx->format_version;
}

size_t zinf_studio_payload_size(void) {
    return PAYLOAD_SIZE;
}

uint64_t zinf_studio_first_data_sector(void) {
    return zinf_ctx->metadata_sectors;
}

uint64_t zinf_studio_mirror_offset(void) {
    return zinf_ctx->mirror_offset;
}
