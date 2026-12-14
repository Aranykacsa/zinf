#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include "config.h"

/* Volume lifecycle (Format v5 alternating checkpoints + legacy v4 read support) */
uint8_t log_format_v5(zinf_ctx_t *ctx);
uint8_t log_format_v5_ex(zinf_ctx_t *ctx, uint16_t format_flags);
uint8_t log_open_volume(zinf_ctx_t *ctx, bool allow_legacy_v4);

/* Metadata management (v5 primary, legacy v4 fallback) */
uint8_t log_get_last_sector(zinf_ctx_t *ctx, uint64_t *last_sector);
uint8_t log_set_last_sector(zinf_ctx_t *ctx, const uint64_t *last_sector);
uint8_t log_init_log_sector(zinf_ctx_t *ctx);

/* Message log (Format v5 crash-safe dedicated/inline + legacy v4 fallback) */
uint8_t log_save_msg(zinf_ctx_t *ctx, uint8_t msg);

/* Synchronous RAID writes */
uint8_t log_raid_u8bit_values(zinf_ctx_t *ctx, uint8_t *buffer, size_t len, uint8_t *header);
uint8_t log_sensor_records(zinf_ctx_t *ctx, uint8_t *buffer, size_t len, size_t record_size);

/* Linear & circular (ring) write plan shared between sync API and async FSM */
typedef struct {
    uint64_t ring_len;     /* Usable logical data sectors in ring (0 in linear mode) */
    uint64_t first_lba;    /* Logical LBA of sector 0 of this batch */
    uint64_t final_last;   /* New last_sector after batch commits */
    uint64_t final_tail;   /* New tail_sector after batch commits */
    uint32_t final_wraps;  /* New ring_wraps after batch commits */
    uint16_t final_flags;  /* New ckpt_flags after batch commits */
    bool     needs_retire; /* True if retire checkpoint required before overwriting */
    uint64_t retire_last;  /* last_sector for retire checkpoint */
    uint64_t retire_tail;  /* tail_sector for retire checkpoint */
    uint16_t retire_flags; /* ckpt_flags for retire checkpoint */
} zinf_write_plan_t;

/* Ring geometry & logical iteration helpers */
uint64_t zinf_storage_ring_capacity(const zinf_ctx_t *ctx);
uint64_t zinf_storage_committed_sectors(const zinf_ctx_t *ctx, uint64_t *first_sector_out);
uint64_t zinf_storage_next_logical_sector(const zinf_ctx_t *ctx, uint64_t lba);
uint8_t  zinf_storage_plan_write(const zinf_ctx_t *ctx, size_t num_chunks, zinf_write_plan_t *plan);
uint64_t zinf_storage_plan_lba(const zinf_ctx_t *ctx, const zinf_write_plan_t *plan, size_t idx);

/* Durable building blocks shared with the async logger */
uint8_t zinf_storage_bounds_check(const zinf_ctx_t *ctx, uint64_t base_cursor, size_t num_chunks);
uint8_t zinf_storage_write_mirror(zinf_ctx_t *ctx, uint64_t logical_sector, uint8_t mirror,
                                  const uint8_t *sector_buf, uint8_t *written_out, uint8_t *degraded_out);
uint8_t zinf_storage_sync(zinf_ctx_t *ctx);
uint8_t zinf_storage_commit_checkpoint(zinf_ctx_t *ctx, uint64_t new_last_sector, uint64_t new_next_seq);
uint8_t zinf_storage_commit_checkpoint_ex(zinf_ctx_t *ctx, uint64_t new_last_sector,
                                          uint64_t new_next_seq, uint16_t new_flags,
                                          uint32_t new_wraps, uint64_t new_tail_sector);
uint8_t zinf_storage_write_next_checkpoint(zinf_ctx_t *ctx, uint64_t new_last_sector,
                                           uint64_t new_next_seq, uint8_t *out_next_slot,
                                           uint64_t *out_next_gen);
uint8_t zinf_storage_write_checkpoint_ex(zinf_ctx_t *ctx, uint64_t new_last_sector,
                                         uint64_t new_next_seq, uint16_t new_flags,
                                         uint32_t new_wraps, uint64_t new_tail_sector,
                                         uint8_t *out_next_slot, uint64_t *out_next_gen);
void    zinf_storage_finalize_checkpoint(zinf_ctx_t *ctx, uint8_t next_slot,
                                         uint64_t next_gen, uint64_t new_last_sector,
                                         uint64_t new_next_seq);
void    zinf_storage_finalize_checkpoint_ex(zinf_ctx_t *ctx, uint8_t next_slot,
                                            uint64_t next_gen, uint64_t new_last_sector,
                                            uint64_t new_next_seq, uint16_t new_flags,
                                            uint32_t new_wraps, uint64_t new_tail_sector);

/* Typed framed record stream sector (0x82) helpers */
void     zinf_typed_sector_begin(uint8_t *sector_buf, uint32_t boot_session, uint64_t first_seq);
bool     zinf_typed_sector_append(uint8_t *sector_buf, uint8_t type_id,
                                  const void *wire_data, uint16_t wire_len,
                                  uint8_t time_base, uint64_t ts_val);
uint16_t zinf_typed_sector_count(const uint8_t *sector_buf);
void     zinf_typed_sector_finish(uint8_t *sector_buf);
