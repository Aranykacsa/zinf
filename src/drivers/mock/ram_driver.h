#pragma once
#include <stdint.h>
#include <stddef.h>
#include "driver.h"

extern driver_t ram_driver;

/* Testing API */
void ram_driver_set_capacity(uint64_t sectors);
void ram_driver_corrupt(uint64_t lba, uint32_t offset, uint8_t val);
void ram_driver_drop_buffer(void);

/* Power-loss & durability barrier simulation API:
 * When cache mode is enabled, write_block() updates the volatile buffer only,
 * and sync() flushes volatile -> durable. ram_driver_power_loss() discards
 * unsynced volatile writes (restoring durable -> volatile).
 * Optional write/sync fault counters fail the N-th write (optionally leaving a
 * torn prefix of `torn_bytes` persisted) or the N-th sync (before/after flush).
 */
void     ram_driver_set_cache_mode(int enabled);
void     ram_driver_reset_faults(void);
void     ram_driver_fail_on_write(uint32_t write_num_1based, uint32_t torn_bytes);
void     ram_driver_fail_on_sync(uint32_t sync_num_1based, int flush_before_fail);
void     ram_driver_power_loss(void);
uint32_t ram_driver_write_count(void);
uint32_t ram_driver_sync_count(void);
const uint8_t *ram_driver_raw_data(size_t *out_len);
void     ram_driver_load_raw(const uint8_t *src, size_t len);
