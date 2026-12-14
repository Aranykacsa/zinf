/* zinf_core_helpers.c
 * Thin C helpers called from Rust zinf-core so Rust does not depend on the
 * exact memory layout of zinf_ctx_t. */
#include "config.h"
#include "driver.h"
#include "api.h"
#include "storage.h"
#include "linux_driver.h"

extern zinf_ctx_t *zinf_ctx;

void zinf_core_use_linux_driver(void) {
    zinf_ctx->driver = &linux_driver;
}

void zinf_core_fix_mirror_offset(void) {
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

void zinf_core_apply_yaml_geometry(uint8_t mirror_count, uint8_t metadata_sectors) {
    if (mirror_count > 0u && mirror_count <= MAX_MIRRORS) {
        zinf_ctx->mirror_count = mirror_count;
    }
    if (metadata_sectors >= 2u) {
        zinf_ctx->metadata_sectors = metadata_sectors;
    }
    zinf_core_fix_mirror_offset();
}

uint8_t zinf_core_open_readonly(void) {
    uint8_t rc = zinf_open_readonly(zinf_ctx);
    if (rc == STORAGE_OK && zinf_ctx->format_version == META_FORMAT_VER_V4) {
        zinf_core_fix_mirror_offset();
    }
    return rc;
}

void zinf_core_close(void) {
    if (zinf_ctx && zinf_ctx->driver && zinf_ctx->driver->deinit) {
        zinf_ctx->driver->deinit(zinf_ctx->driver);
    }
    if (zinf_ctx) {
        zinf_ctx->is_open          = 0u;
        zinf_ctx->bad_sector_count = 0u;
    }
}

uint16_t zinf_core_format_version(void)    { return zinf_ctx->format_version; }
size_t   zinf_core_payload_size(void)      { return PAYLOAD_SIZE; }
uint32_t zinf_core_sector_size(void)       { return zinf_ctx->sector_size; }
uint8_t  zinf_core_mirror_count(void)      { return zinf_ctx->mirror_count; }
uint8_t  zinf_core_metadata_sectors(void)  { return zinf_ctx->metadata_sectors; }
uint64_t zinf_core_first_data_sector(void) { return zinf_ctx->metadata_sectors; }
uint64_t zinf_core_mirror_offset(void)     { return zinf_ctx->mirror_offset; }
uint64_t zinf_core_total_sectors(void)     { return zinf_ctx->driver ? zinf_ctx->driver->total_sectors : 0u; }
uint64_t zinf_core_ring_capacity(void)     { return zinf_storage_ring_capacity(zinf_ctx); }
uint64_t zinf_core_committed_sectors(uint64_t *first_out) {
    return zinf_storage_committed_sectors(zinf_ctx, first_out);
}
uint64_t zinf_core_next_logical_sector(uint64_t lba) {
    return zinf_storage_next_logical_sector(zinf_ctx, lba);
}
uint16_t zinf_core_ckpt_flags(void)        { return zinf_ctx->ckpt_flags; }
uint32_t zinf_core_ring_wraps(void)        { return zinf_ctx->ring_wraps; }
uint64_t zinf_core_tail_sector(void)       { return zinf_ctx->tail_sector; }
uint64_t zinf_core_last_sector(void)       { return zinf_ctx->last_sector; }
uint64_t zinf_core_generation(void)        { return zinf_ctx->generation; }
uint32_t zinf_core_boot_session(void)      { return zinf_ctx->boot_session; }
uint64_t zinf_core_next_seq(void)          { return zinf_ctx->next_seq; }
uint8_t  zinf_core_active_slot(void)       { return zinf_ctx->active_ckpt_slot; }
uint16_t zinf_core_msg_write_pos(void)     { return zinf_ctx->msg_write_pos; }
uint16_t zinf_core_msg_capacity(void)      { return zinf_msg_log_capacity(zinf_ctx); }

uint8_t zinf_core_scrub_volume(zinf_scrub_report_t *report) {
    return zinf_scrub_volume(zinf_ctx, report);
}
