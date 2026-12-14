---
id: architecture
title: Architecture
sidebar_label: Architecture
sidebar_position: 3
description: Layer design, Format v5 durable commits, fixed-workspace async logger, RAID layout, and data flows.
---

# Architecture

## System Overview

```
┌────────────────────────────────────────────────────────────────────┐
│                       Application / RTOS                           │
│   Bare-metal main loop + ISRs  |  Zephyr threads  |  Linux / CLI   │
└───────────────┬───────────────────────────────────┬────────────────┘
                │ zinf_submit / zinf_process        │ zinf_open / zinf_format
                ▼                                   │ zinf_write_record / scrub
┌──────────────────────────────────────┐            │
│   Fixed-Workspace Async Logger &     │            │
│   Card Hot-Swap Monitor              │            │
│   core/async/zinf_async.{c,h}        │            │
│   - Zero-malloc ring buffer          │            │
│   - ISR-safe nonblocking submit      │            │
│   - Flush boundary isolation         │            │
│   - Incremental 1-step commit FSM    │            │
│   - zinf_media_poll() / reopen       │            │
└───────────────┬──────────────────────┘            │
                ▼                                   ▼
┌────────────────────────────────────────────────────────────────────┐
│                          API Layer                                 │
│   core/api/api.{c,h}   (umbrella header: src/include/zinf.h)       │
│   zinf_format[_ring](), zinf_open[_readonly](), zinf_remount(),    │
│   zinf_write_record(), raid_sensor_values(), raid_read(),          │
│   zinf_reader_{init,seek_seq,next}(), save_msg(),                  │
│   zinf_check_sector(), zinf_recover_sector(), zinf_scrub[_volume]()│
└──────────────────────────────┬─────────────────────────────────────┘
                               ▼
┌────────────────────────────────────────────────────────────────────┐
│                        Storage Engine                              │
│   core/storage/storage.{c,h}                                       │
│   - Format v5 alternating CRC32 checkpoints (Slot A / Slot B)      │
│   - Optional ring planner + Barrier-0 retire-before-overwrite      │
│   - Two-barrier write-ahead commits (sync data -> ckpt -> sync)    │
│   - 0x82 typed framed records + 0x81 counted + legacy v4 read      │
│   - RAID-1 mirroring across mirror_offset + majority voting        │
└───────────┬─────────────────────────────────────────┬──────────────┘
            ▼                                         ▼
┌─────────────────────┐                     ┌────────────────────────┐
│  Helper / CRC32     │                     │  Generated Config      │
│  core/helper/       │                     │  config.h / config.c   │
│  zinf_crc32()       │                     │  (from zinf.yaml)      │
│  driver.h           │                     │  zinf_ctx_t + codecs   │
└───────────┬─────────┘                     └────────────────────────┘
            ▼
┌────────────────────────────────────────────────────────────────────┐
│                       Driver Interface (driver_t)                  │
│   init, deinit, read_block, write_block, [read/write_blocks], sync │
└────┬──────────────────────┬───────────────────────┬────────────────┘
     ▼                      ▼                       ▼
┌──────────────────┐ ┌───────────────────────────┐ ┌────────────────┐
│  Linux Block     │ │  SPI SD Card Core +       │ │  RAM Mock      │
│  linux_driver.c  │ │  Pin-Configurable Targets │ │  ram_driver.c  │
│  loop / mmcblk / │ │  - STM32F4 bare-metal     │ │  volatile /    │
│  SATA & NVMe SSD │ │  - RP2350 (Pico SDK)      │ │  power-loss &  │
│  (4Kn + fsync)   │ │  - RPi4 spidev + GPIO CS  │ │  torn-write    │
│                  │ │  - Zephyr SPI + shared bus│ │  fault hooks   │
└──────────────────┘ └───────────────────────────┘ └────────────────┘
```

---

## Core Design Principles

1. **Zero dynamic allocation in embedded paths:** All core storage, synchronous typed writes, and the asynchronous logger operate purely on stack and caller-supplied fixed buffers. The application chooses its exact RAM workspace budget.
2. **Non-destructive open vs. explicit format:** `zinf_open()` never writes to media. Non-ZINF, corrupted, or legacy Format v4 volumes return explicit error codes (`STORAGE_ERR_INVALID_FORMAT`, `STORAGE_ERR_CORRUPT`, `STORAGE_ERR_UNSUPPORTED_VERSION`) without modifying a single byte. Creating a new volume always requires an explicit `zinf_format()` call.
3. **Crash-safe durable commits (Format v5):** Every committed batch writes all mirrored data sectors, invokes `driver->sync()` (**Barrier 1**), writes the next CRC32-protected checkpoint into the alternate physical slot (`Slot A` ↔ `Slot B`) with `generation + 1`, and invokes `driver->sync()` (**Barrier 2**) before updating RAM state or acknowledging durable completion.
4. **Separate RAM acceptance vs. durable completion:** `zinf_submit()` is bounded and nonblocking (safe in ISRs and producer threads). Durable completion is delivered asynchronously via callback and queryable via `zinf_batch_status()` only after Barrier 2 succeeds.
5. **Single external YAML schema:** Firmware codegen (`tools/zinf_gen.py`) and ZINF Studio decoding read the same `zinf.yaml` schema, supporting mixed record types (`data_types[].id`), optional timestamps (`utc_ms`, `boot_ms`, `utc_us`, `boot_us`), and boot-session tracking across restarts.

---

## RAID Mirroring & Allocation Layout

Mirrors are placed at a runtime-computed stride `mirror_offset` derived from the actual device capacity reported by `driver->init()`:

```
mirror_offset = floor((total_sectors - metadata_sectors) / mirror_count)
physical_sector(L, m) = L + m * mirror_offset    (m in 0 .. mirror_count - 1)
```

For the default Format v5 layout (`metadata_sectors = 4`, `mirror_count = 3`):

```
Sector 0                  -> Checkpoint Slot A (CRC32, generation G)
Sector 1                  -> Checkpoint Slot B (CRC32, generation G +/- 1)
Sectors 2 .. 3            -> Dedicated message log (1,024 bytes)
Sectors 4 .. 4 + M - 1    -> Data sectors, Mirror 0
Sectors 4+M .. 4+2*M - 1  -> Data sectors, Mirror 1
Sectors 4+2M .. 4+3*M - 1 -> Data sectors, Mirror 2
```

When `mirror_count >= 3`, `raid_read()` performs majority voting across CRC-valid copies (a copy wins if it appears `> mirror_count / 2` times).

---

## Async Commit State Machine

`zinf_process()` advances one incremental I/O step per call across up to seven states (including optional Barrier-0 retire-before-overwrite states when a circular ring volume wraps over older committed sectors):

```
IDLE
  │ (sealed batch available; zinf_storage_plan_write() computes target LBAs)
  ├─► [ring overwrite only] RETIRE_CKPT ──► writes retire checkpoint advancing tail_sector
  │                               │
  │                               ▼
  │                         SYNC_RETIRE ──► Barrier 0: driver->sync() (old LBAs retired)
  │                               │
  ▼◄──────────────────────────────┘
WRITE_MIRROR ──► writes 1 physical mirror of 1 packed 0x82 sector per call
  │ (all mirrors of all batch sectors written; >= 1 mirror succeeded per sector)
  ▼
SYNC_DATA    ──► Barrier 1: driver->sync()
  │
  ▼
WRITE_CKPT   ──► writes next alternating Format v5 checkpoint to (1 - active_ckpt_slot)
  │
  ▼
SYNC_CKPT    ──► Barrier 2: driver->sync()
  │
  ▼
COMMITTED    ──► updates ctx, releases workspace bytes, invokes on_complete()
```

- **Bare-metal (Option A):** ISRs and application code call `zinf_submit()` / `zinf_request_flush()`; the main loop calls `zinf_process()`, bounding latency per iteration to one sector write or one sync barrier.
- **Zephyr RTOS:** `zinf_zephyr_logger_t` runs a dedicated worker thread woken by `k_sem_give()` from `notify_work` and calls `zinf_process()` until `zinf_has_work()` is false.
- **Medium full (`STORAGE_ERR_FULL`) vs. Ring mode:** In linear mode, bounds are checked before writing any sector so full media fail the batch terminally without touching committed data. In ring mode (`zinf_format_ring()`), Barrier 0 durably retires old sectors before overwriting them so power loss never corrupts live readable sectors.

---

## Host Tooling & ZINF Studio Stack

```
crates/zinf-core (Rust + C11 storage core FFI)
  ├── crates/zinf-export   ──► Headless CLI (scan, info, scrub, CSV/JSONL/Parquet export)
  └── zinf-studio/src-tauri ──► Tauri 2 backend ──► Svelte 5 + TailwindCSS v4 + shadcn-svelte UI
                                                    (Volume cards, interactive charts, table, YAML editor)
```

---

## Shared SPI Bus Architecture

Embedded targets frequently connect both the SD card and SPI sensors to a single SPI controller. `sd_spi_ops_t` provides optional `bus_lock`, `bus_unlock`, and `set_speed` callbacks. Every SD transaction acquires `bus_lock`, runs the full command/data/busy sequence, deasserts SD CS, clocks a trailing `0xFF` byte so the SD card releases MISO (tri-state), and releases `bus_unlock` on every exit path. Companion sensor helpers (`zinf_stm32f4_spi_transfer_device`, `zinf_rp2350_spi_transfer_device`, `zinf_rpi4_spi_transfer_device`, `zinf_zephyr_spi_transfer_sensor`) use the same lock to interleave sensor transfers safely.

---

## Startup & Shutdown Lifecycle

```
1. Initialize target bus driver (STM32F4 / RP2350 / RPi4 / Zephyr / Linux)
2. setup_storage(&ctx)              -> driver->init(), defaults, mirror_offset
3. zinf_open(&ctx)                  -> non-destructive v5 recovery (new boot_session)
     (or zinf_format(&ctx) / zinf_format_ring(&ctx) explicitly on disposable media)
4. Optional: zinf_scrub_volume(&ctx, &report)  -> verifies/repairs linear or wrapped ring mirrors
5. zinf_logger_init(&logger, &cfg)  -> bind caller RAM workspace & completion callback
6. Runtime: zinf_submit() from producers/ISRs + zinf_process() (or Zephyr worker)
            Optional: zinf_reader_init() / zinf_reader_seek_seq() / zinf_reader_next() for telemetry offload
            Optional: zinf_media_poll(&monitor) for removable-card hot-swap & remount
7. Shutdown / before card removal: zinf_close(&logger) + zinf_close_ctx(&ctx)
```
