---
id: api-reference
title: API Reference
sidebar_label: API Reference
sidebar_position: 6
description: Public C11 storage lifecycle, synchronous write/read, fixed-workspace async logger, Zephyr integration, and recovery APIs.
---

# API Reference

Include the single umbrella header to access all public APIs:

```c
#include "zinf.h"
```

`zinf.h` pulls in `config.h`, `driver.h`, `api.h`, and `zinf_async.h`. For Zephyr applications using the preconfigured SPI backend and background worker thread, include `#include "zinf_zephyr.h"` (which also includes `zinf.h`).

All core operations are pure C11 with **zero dynamic memory allocation (`malloc`-free)** in the embedded write/async paths.

---

## Return Codes

See [Configuration — Return Codes](configuration.md#return-codes) for the full table of `STORAGE_*` (`0..12`) and `DRIVER_*` (`0..3`) constants.

---

## 1. Volume Lifecycle (`core/api/api.h`)

### `setup_storage`

```c
uint8_t setup_storage(zinf_ctx_t *ctx);
```

Initializes `ctx->driver`, populates defaults via `zinf_ctx_init_defaults(ctx)`, and computes `mirror_offset` from `driver->total_sectors`. Does **not** format or modify storage media.

- **Ownership & lifetime:** `ctx` and `ctx->driver` must outlive all subsequent ZINF operations.
- **Calling context:** Initialization / thread / main loop (not ISR).
- **Blocking:** Blocks while `driver->init()` initializes hardware (e.g. SD card SPI init + CSD read).
- **Errors:** `STORAGE_OK`, `STORAGE_ERR_PARAM`, `STORAGE_ERR_DRIVER`.

---

### `zinf_format`, `zinf_format_ring`, `zinf_format_ex`

```c
uint8_t zinf_format(zinf_ctx_t *ctx);
uint8_t zinf_format_ring(zinf_ctx_t *ctx);
uint8_t zinf_format_ex(zinf_ctx_t *ctx, uint16_t format_flags);
```

Explicitly formats the storage medium as a **Format v5** volume. Clears metadata sectors `[log_sector .. log_sector + metadata_sectors - 1]`, writes the initial CRC32-protected checkpoint (`generation = 1`, `boot_session = 0`, `next_seq = 0`, `last_sector = log_sector + metadata_sectors - 1`) to Slot A (`log_sector + 0`), and calls `driver->sync()`.

- `zinf_format(ctx)` formats in **linear mode** (`ZINF_FMT_LINEAR`, stops at `STORAGE_ERR_FULL`).
- `zinf_format_ring(ctx)` formats in **circular/ring overwrite mode** (`ZINF_FMT_RING = ZINF_CKPT_FLAG_RING_MODE`), using retire-before-overwrite Barrier-0 checkpoints so power cuts during wraparound never corrupt live committed sectors. Requires usable ring capacity `>= 2` logical sectors.
- **Ownership & lifetime:** Mutates `ctx` runtime state and overwrites metadata sectors on the medium.
- **Calling context:** Initialization / thread / main loop (not ISR).
- **Blocking:** Performs metadata sector writes and `driver->sync()`.
- **Errors:** `STORAGE_OK`, `STORAGE_ERR_PARAM`, `STORAGE_ERR_FULL`, `STORAGE_ERR_DRIVER`.

---

### `zinf_open`

```c
uint8_t zinf_open(zinf_ctx_t *ctx);
```

Non-destructively opens an existing Format v5 volume for appending. Reads Checkpoint Slot A and Slot B, validates magic, format version (`5`), CRC32, geometry, and `last_sector` bounds, selects the valid slot with the highest `generation`, restores `ctx` geometry/cursor/sequence fields, and increments `ctx->boot_session` in RAM for the new write session.

- **Non-destructive guarantee:** **Never writes to the medium** under any outcome (success or error). Existing bytes on non-ZINF, damaged, or legacy v4 cards remain bit-for-bit unchanged.
- **Calling context:** Initialization / thread / main loop (not ISR).
- **Blocking:** Reads 2 sectors (`log_sector + 0`, `log_sector + 1`).
- **Errors:**
  - `STORAGE_OK` — valid Format v5 volume opened; ready for appends
  - `STORAGE_ERR_INVALID_FORMAT` (`7`) — medium does not contain a recognizable ZINF header
  - `STORAGE_ERR_CORRUPT` (`8`) — recognizable ZINF header present, but both checkpoints failed CRC or range checks
  - `STORAGE_ERR_UNSUPPORTED_VERSION` (`12`) — recognizable ZINF header with legacy Format v4 or unsupported version (embedded firmware must explicitly call `zinf_format()` if reformatting is desired)
  - `STORAGE_ERR_DRIVER` (`2`) — driver read failure
  - `STORAGE_ERR_PARAM` (`1`) — invalid context or driver pointer

---

### `zinf_open_readonly`

```c
uint8_t zinf_open_readonly(zinf_ctx_t *ctx);
```

Non-destructively opens either a **Format v5** or **legacy Format v4** volume for read-only inspection and export (used by ZINF Studio and host tools). Never writes to the medium and does not increment `boot_session`.

- **Calling context:** Thread / host process (not ISR).
- **Blocking:** Reads metadata sectors (`log_sector + 0`, `log_sector + 1`).
- **Errors:** `STORAGE_OK`, `STORAGE_ERR_INVALID_FORMAT`, `STORAGE_ERR_CORRUPT`, `STORAGE_ERR_UNSUPPORTED_VERSION` (unknown versions other than 4/5), `STORAGE_ERR_DRIVER`, `STORAGE_ERR_PARAM`.

---

### `zinf_close_ctx` & `zinf_remount`

```c
uint8_t zinf_close_ctx(zinf_ctx_t *ctx);
uint8_t zinf_remount(zinf_ctx_t *ctx, bool auto_format_if_blank, uint16_t format_flags);
```

- `zinf_close_ctx()` synchronizes if open, invokes `driver->deinit()`, clears `is_open` and `bad_sector_count`, preparing for clean removable-media removal.
- `zinf_remount()` closes/deinitializes if open, re-runs `driver->init()`, and calls `zinf_open()`. If `auto_format_if_blank` is `true` and `zinf_open()` returns `STORAGE_ERR_INVALID_FORMAT` (blank non-ZINF media), it formats the medium with `format_flags` (`ZINF_FMT_LINEAR` or `ZINF_FMT_RING`). It **never** reformats `STORAGE_ERR_CORRUPT` or `STORAGE_ERR_UNSUPPORTED_VERSION` media.

---

### `init_log_sector`

```c
uint8_t init_log_sector(zinf_ctx_t *ctx);
```

Compatibility alias for `zinf_format(ctx)`. New code should call `zinf_format()` explicitly.

---

## 2. Fixed-Workspace Asynchronous Logger (`core/async/zinf_async.h`)

The asynchronous logger decouples high-rate or interrupt-context producers from slow storage I/O using a fixed caller-supplied RAM workspace.

### Execution & Durability Contract

1. **RAM acceptance (`zinf_submit`)** and **durable commit completion** are strictly separate acknowledgements.
2. **RAM acceptance** copies the serialized record into the fixed ring buffer and returns `STORAGE_OK` plus a non-zero `zinf_batch_id_t`.
3. **Durable completion** transitions that batch to `ZINF_BATCH_COMMITTED` (reported via `on_complete` and `zinf_batch_status()`) **only after**:
   - all mirrored data sectors of the batch have been written,
   - **Barrier 1:** `driver->sync()` succeeded,
   - the next alternating Format v5 checkpoint sector has been written, and
   - **Barrier 2:** `driver->sync()` succeeded.
4. **Ordering:** Records are persisted in strict FIFO acceptance order with monotonically increasing global `seq` numbers. Batches commit in strict FIFO order.
5. **Flush isolation:** `zinf_request_flush()` / `zinf_flush()` seals the current open batch covering all prior accepted submissions. Submissions arriving afterward enter a newer batch and cannot delay completion of the flushed batch.
6. **Card removal / replacement & hot-swap:** Close the logger with `zinf_close()` before removing media, or use the built-in `zinf_media_monitor_t` / `zinf_media_poll()` helper together with `zinf_remount()` and `zinf_logger_reopen()` to cleanly close/deinit on card removal and remount/reopen on card insertion using the same fixed workspace.

### Key Types

```c
typedef uint32_t zinf_batch_id_t;

typedef enum {
    ZINF_BATCH_UNKNOWN   = 0, /* never issued or evicted from history ring */
    ZINF_BATCH_PENDING   = 1, /* accepted in RAM; not yet durable          */
    ZINF_BATCH_COMMITTED = 2, /* durable through Barrier 2                 */
    ZINF_BATCH_FAILED    = 3  /* terminal error (FULL or DRIVER)           */
} zinf_batch_state_t;

typedef struct {
    zinf_batch_id_t id;
    uint8_t         state;             /* zinf_batch_state_t                    */
    uint8_t         status;            /* STORAGE_OK / WARN_DEGRADED / ERR_*    */
    uint32_t        records_committed; /* count made durable (0 on failure)     */
} zinf_batch_result_t;

typedef void (*zinf_complete_cb_t)(const zinf_batch_result_t *result, void *user_ctx);
```

### `zinf_logger_init`

```c
uint8_t zinf_logger_init(zinf_logger_t *log, const zinf_logger_cfg_t *cfg);
```

Initializes a caller-allocated `zinf_logger_t` using a fixed RAM buffer `cfg->workspace` (`cfg->workspace_size >= ZINF_WORKSPACE_MIN_SIZE = 128` bytes).

- **Ownership & lifetime:** Caller owns both `*log` and `cfg->workspace`; both must remain valid until `zinf_close()` returns.
- **Calling context:** Initialization / thread / main loop (not ISR).
- **Blocking:** Nonblocking; performs no storage I/O.
- **Errors:** `STORAGE_OK`, `STORAGE_ERR_PARAM`, `STORAGE_ERR_NOT_OPEN` (if `ctx` was not opened or formatted), `STORAGE_ERR_UNSUPPORTED_VERSION` (if `ctx->format_version != 5`).

---

### `zinf_submit`

```c
uint8_t zinf_submit(zinf_logger_t *log, uint8_t type_id,
                    const void *wire_data, uint16_t wire_len,
                    const zinf_timestamp_t *ts, zinf_batch_id_t *out_batch_id);
```

Accepts one serialized measurement record (produced by `<type>_to_wire()`) into the RAM workspace. Pass `ts = NULL` (or `ts->time_base == ZINF_TIME_NONE`) when no timestamp is attached.

- **Ownership & lifetime:** `wire_data` and `*ts` are copied into the workspace before return. The caller may immediately reuse or discard its buffers. On any error (including `STORAGE_ERR_QUEUE_FULL`), **ownership remains with the caller** and all previously accepted records stay intact.
- **Calling context:** Thread, main loop, or **ISR** (supply `irq_lock` / `irq_unlock` in `cfg->lock_ops` whenever an ISR or multiple threads submit concurrently).
- **Blocking:** Bounded `O(wire_len)` memory copy; never performs or waits on storage I/O.
- **Ordering:** Strictly FIFO; each accepted record joins the currently open batch and auto-seals when a sector fills.
- **Completion tracking:** On `STORAGE_OK`, `*out_batch_id` (if non-NULL) receives the batch ID that will later reach `ZINF_BATCH_COMMITTED` or `ZINF_BATCH_FAILED`.
- **Errors:**
  - `STORAGE_OK` — accepted into RAM (not yet durable)
  - `STORAGE_ERR_QUEUE_FULL` (`9`) — workspace ring or pending-batch table is full; previously accepted records preserved
  - `STORAGE_ERR_CLOSED` (`10`) — logger is closing or closed
  - `STORAGE_ERR_PARAM` (`1`) — NULL pointer, `type_id == 0`, `wire_len == 0` or exceeds `ZINF_TYPED_MAX_WIRE_SIZE`, or invalid `time_base`

---

### `zinf_request_flush`

```c
uint8_t zinf_request_flush(zinf_logger_t *log, zinf_batch_id_t *out_batch_id);
```

Seals the currently open batch (if non-empty) so all prior accepted submissions are scheduled for immediate commit and invokes `lock_ops.notify_work` if configured. Later submissions start a new batch and cannot delay the sealed batch.

- **Calling context:** Thread, main loop, or **ISR**.
- **Blocking:** `O(1)`, nonblocking.
- **Output:** `*out_batch_id` (if non-NULL) receives the sealed batch ID (or the latest pending/completed batch ID if no open records existed).
- **Errors:** `STORAGE_OK`, `STORAGE_ERR_PARAM`.

---

### `zinf_process`

```c
uint8_t zinf_process(zinf_logger_t *log);
```

Bare-metal main-loop / worker-thread progress function (**Option A**). Executes **at most one storage I/O step** per call: either one physical sector write (one mirror of one data sector or one checkpoint sector) or one `driver->sync()` barrier. Invokes `on_complete` (outside `irq_lock`) when a batch reaches a terminal durable state.

- **Calling context:** Main loop or dedicated worker thread (**must NOT be called from an ISR**).
- **Blocking:** May block for the duration of at most one `driver->write_block()` or `driver->sync()` call. Returns immediately when idle.
- **Error delivery:** Returns `STORAGE_OK` after advancing (or when idle), or `STORAGE_ERR_PARAM` for NULL. Medium-full (`STORAGE_ERR_FULL`) and I/O (`STORAGE_ERR_DRIVER`) failures are reported through the failing batch's terminal result (`state == ZINF_BATCH_FAILED`, `status == STORAGE_ERR_FULL` / `STORAGE_ERR_DRIVER`) while preserving all previously committed data on the medium.

---

### `zinf_has_work`

```c
bool zinf_has_work(const zinf_logger_t *log);
```

Returns `true` if there is an active commit FSM step or at least one sealed pending batch awaiting `zinf_process()`.

- **Calling context:** Thread, main loop, or ISR.
- **Blocking:** `O(1)`, nonblocking.

---

### `zinf_batch_status`

```c
uint8_t zinf_batch_status(const zinf_logger_t *log, zinf_batch_id_t batch_id,
                          zinf_batch_result_t *out);
```

Queries the current (`ZINF_BATCH_PENDING`) or terminal (`ZINF_BATCH_COMMITTED` / `ZINF_BATCH_FAILED`) state of `batch_id`. Recent terminal outcomes are retained in an internal ring of `ZINF_BATCH_HISTORY_SIZE` (32) entries.

- **Calling context:** Thread, main loop, or ISR.
- **Blocking:** `O(1)`, nonblocking.
- **Errors:** `STORAGE_OK`, `STORAGE_ERR_PARAM`.

---

### `zinf_flush`

```c
uint8_t zinf_flush(zinf_logger_t *log);
```

Seals all submissions accepted prior to the call and blocks until that batch reaches a terminal durable outcome. Later submissions arriving from other threads or ISRs do not delay this call.

- **Calling context:** Thread or main loop (**not ISR**).
- **Blocking:** If `lock_ops.wait_batch` is set (e.g. Zephyr worker thread), waits on the worker; otherwise drives `zinf_process()` directly until complete.
- **Returns:** Terminal batch status (`STORAGE_OK`, `STORAGE_WARN_DEGRADED`, `STORAGE_ERR_FULL`, `STORAGE_ERR_DRIVER`, or `STORAGE_ERR_PARAM`).

---

### `zinf_close`

```c
uint8_t zinf_close(zinf_logger_t *log);
```

Orderly shutdown: atomically rejects any new `zinf_submit()` calls with `STORAGE_ERR_CLOSED`, seals and drains every previously accepted batch through Barrier 2, and marks the logger closed. Once `zinf_close()` returns `STORAGE_OK` (or `STORAGE_WARN_DEGRADED`), all accepted measurements are durable and it is safe to power off or remove/replace the storage card.

- **Calling context:** Thread or main loop (**not ISR**).
- **Blocking:** Blocks until all accepted batches reach a terminal state.
- **Returns:** `STORAGE_OK`, `STORAGE_WARN_DEGRADED`, or the first fatal storage error (`STORAGE_ERR_FULL`, `STORAGE_ERR_DRIVER`, `STORAGE_ERR_PARAM`).

---

### `zinf_logger_reopen` & Card Hot-Swap Monitor (`core/async/zinf_async.h`)

```c
uint8_t zinf_logger_reopen(zinf_logger_t *log, zinf_ctx_t *ctx);

uint8_t zinf_media_monitor_init(zinf_media_monitor_t *mon, zinf_ctx_t *ctx,
                                zinf_logger_t *logger,
                                bool (*card_present)(void *user_ctx),
                                void *user_ctx,
                                bool auto_format_if_blank,
                                uint16_t format_flags);

zinf_media_event_t zinf_media_poll(zinf_media_monitor_t *mon);
```

- `zinf_logger_reopen()` re-attaches a closed `zinf_logger_t` to a freshly remounted Format v5 `zinf_ctx_t`, keeping the caller's fixed workspace, completion callback, and lock hooks intact.
- `zinf_media_poll()` detects card-presence transitions (`ZINF_MEDIA_REMOVED`, `ZINF_MEDIA_INSERTED`, `ZINF_MEDIA_INSERT_ERR`, `ZINF_MEDIA_UNCHANGED`), automatically closing the logger and deinitializing the driver on removal and running `zinf_remount()` + `zinf_logger_reopen()` on insertion.

---

## 3. Synchronous Write, Readback & Offload APIs (`core/api/api.h`)

### `zinf_write_record`

```c
uint8_t zinf_write_record(zinf_ctx_t *ctx, uint8_t type_id,
                          const void *wire_data, uint16_t wire_len,
                          const zinf_timestamp_t *ts);
```

Synchronously writes a single typed record inside a Format v5 `0x82` sector, executes Barrier 1, publishes the next alternating checkpoint, and executes Barrier 2 before returning. Zero heap allocation.

- **Calling context:** Thread / main loop (not ISR).
- **Blocking:** Full mirrored sector write + checkpoint write + two `sync()` barriers.
- **Errors:** `STORAGE_OK`, `STORAGE_WARN_DEGRADED`, `STORAGE_ERR_FULL`, `STORAGE_ERR_DRIVER`, `STORAGE_ERR_NOT_OPEN`, `STORAGE_ERR_UNSUPPORTED_VERSION`, `STORAGE_ERR_PARAM`.

---

### `raid_sensor_values`

```c
#ifdef ZINF_TYPE_SENSOR_T_ID
uint8_t raid_sensor_values(zinf_ctx_t *ctx, sensor_t *buffer, size_t len);
#endif
```

Synchronously serializes and RAID-writes an array of `sensor_t` readings into `0x81` counted sectors using a fixed stack buffer (zero `malloc`), committing the Format v5 checkpoint with two sync barriers once every logical sector in the batch has at least one written mirror. Only declared when `sensor_t` exists in the active YAML schema.

- **Errors:** `STORAGE_OK`, `STORAGE_WARN_DEGRADED`, `STORAGE_ERR_FULL`, `STORAGE_ERR_DRIVER`, `STORAGE_ERR_PARAM`.

---

### `raid_read` & `raid_read_with_header`

```c
uint8_t raid_read(zinf_ctx_t *ctx, uint64_t logical_sector, uint8_t *payload);
uint8_t raid_read_with_header(zinf_ctx_t *ctx, uint64_t logical_sector,
                              uint8_t *payload, uint8_t *header);
```

Reads all non-blacklisted mirrors of `logical_sector`, verifies each sector's CRC32, and applies majority voting when `mirror_count >= 3` (or selects the first valid copy when `mirror_count < 3`). `raid_read_with_header` also outputs the CRC-verified header byte (`0x82`, `0x81`, `0x01`). `payload` must be at least `PAYLOAD_SIZE` bytes.

- **Errors:** `STORAGE_OK`, `STORAGE_ERR_PARAM`, `STORAGE_ERR_DRIVER`, `STORAGE_ERR_UNRECOVERABLE`.

---

### `save_msg`

```c
uint8_t save_msg(zinf_ctx_t *ctx, uint8_t *msg);
```

Appends one byte to the persistent message log (crash-safe in Format v5 via dedicated sectors when `metadata_sectors >= 3` or inline checkpoint log when `metadata_sectors == 2`). Query available capacity with `zinf_msg_log_capacity(ctx)`.

- **Errors:** `STORAGE_OK`, `STORAGE_ERR_LOG_FULL`, `STORAGE_ERR_DRIVER`, `STORAGE_ERR_PARAM`.

---

### `get_last_sector`, `read_sector`, `write_sector`

```c
uint8_t get_last_sector(zinf_ctx_t *ctx, uint64_t *last_sector);
int     read_sector(zinf_ctx_t *ctx, uint64_t sector, uint8_t *buffer);
int     write_sector(zinf_ctx_t *ctx, uint64_t sector, const uint8_t *buffer);
```

- `get_last_sector()` returns the latest committed logical sector LBA from the active Format v5 checkpoint (or legacy v4 copy slots).
- `read_sector()` / `write_sector()` perform raw single-sector I/O bypassing RAID and CRC.

---

### Embedded Readback / Telemetry Offload Cursor (`zinf_reader_*`)

Zero-heap, caller-allocated iterator for reading committed records chronologically across linear and wrapped ring Format v5 volumes (as well as legacy `0x81`/`0x01` sectors) — ideal for BLE, LoRa, Wi-Fi, or UART telemetry offload:

```c
uint8_t zinf_reader_init(zinf_reader_t *r, zinf_ctx_t *ctx);
uint8_t zinf_reader_seek_seq(zinf_reader_t *r, uint64_t min_seq);
uint8_t zinf_reader_next(zinf_reader_t *r, zinf_record_view_t *out);
```

- `zinf_reader_init()` positions `*r` at the oldest committed sector (`tail_sector` when ring-wrapped, else `metadata_sectors`).
- `zinf_reader_seek_seq()` fast-skips committed `0x82` sectors whose records precede `min_seq` and positions `*r` so the next `zinf_reader_next()` returns the first record with `seq >= min_seq` (or `STORAGE_ERR_EOF` when caught up).
- `zinf_reader_next()` populates `out` (`seq`, `sector`, `boot_session`, `record_index`, `type_id`, `time_base`, `timestamp`, `wire_len`, `wire`). Unpack `out->wire` safely using the generated `<type>_from_wire(out->wire, out->wire_len, &sample)`. Unreadable sectors are skipped and counted in `r->skipped_sectors`. Returns `STORAGE_ERR_EOF` (`13`) at end of log.

---

## 4. Fault Detection and Recovery (`core/api/api.h`)

All recovery calls are explicit (never triggered implicitly during writes or reads):

```c
bool    zinf_is_bad_sector(const zinf_ctx_t *ctx, uint64_t lba);
uint8_t zinf_mark_bad_sector(zinf_ctx_t *ctx, uint64_t lba);
void    zinf_clear_bad_sectors(zinf_ctx_t *ctx);

uint8_t zinf_check_sector(zinf_ctx_t *ctx, uint64_t logical_sector,
                           zinf_sector_health_t *out);
uint8_t zinf_recover_sector(zinf_ctx_t *ctx, uint64_t logical_sector);
uint8_t zinf_scrub(zinf_ctx_t *ctx, uint64_t start, uint64_t end,
                   zinf_scrub_report_t *report);
uint8_t zinf_scrub_volume(zinf_ctx_t *ctx, zinf_scrub_report_t *report);
```

- `zinf_check_sector()` is pure read-only and populates `out->status[]` (`ZINF_MIRROR_OK`, `IO_ERR`, `CRC_FAIL`, `BLACKLIST`) and `out->valid_count`.
- `zinf_recover_sector()` copies a verified valid mirror over failed mirrors, reads back to verify CRC, and blacklists physical LBAs whose repair fails. Returns `STORAGE_OK` only when every attempted repair verifies, `STORAGE_WARN_DEGRADED` if a target write/readback failed, `STORAGE_ERR_DRIVER` on source read error, or `STORAGE_ERR_UNRECOVERABLE` if no valid copy exists.
- `zinf_scrub()` scans `[start..end]` inclusive without stopping early and records `checked`, `healthy`, `repaired`, `unrecoverable`, and `repair_failed` counts in `*report`.
- `zinf_scrub_volume()` scrubs every committed logical sector of an opened volume in chronological order (handling both linear and wrapped ring volumes).

---

## 5. Zephyr RTOS Integration (`zephyr/zinf_zephyr.h`)

```c
int     zinf_zephyr_sd_init(zinf_zephyr_sd_bus_t *bus,
                            const struct device *spi_dev,
                            const struct gpio_dt_spec *cs_gpio,
                            uint32_t run_freq_hz,
                            struct k_mutex *bus_mutex);

int     zinf_zephyr_spi_transfer_sensor(zinf_zephyr_sd_bus_t *bus,
                                        const struct gpio_dt_spec *sensor_cs,
                                        const uint8_t *tx, uint8_t *rx, size_t len);

uint8_t zinf_zephyr_logger_init(zinf_zephyr_logger_t *zlog, zinf_ctx_t *ctx,
                                void *workspace, size_t workspace_size,
                                zinf_complete_cb_t on_complete, void *complete_ctx);

uint8_t zinf_zephyr_logger_close(zinf_zephyr_logger_t *zlog);
```

`zinf_zephyr_logger_init()` configures ISR-safe `irq_lock`/`irq_unlock`, `k_mutex` I/O locking, `k_sem` worker wakeup, and `k_condvar` flush waiting, then spawns the background worker thread sized by `CONFIG_ZINF_WORKER_STACK_SIZE` and `CONFIG_ZINF_WORKER_PRIORITY`. Multiple Zephyr threads and ISRs may submit concurrently via `zinf_submit(&zlog.logger, ...)`.

---

## 6. Helper (`core/helper/helper.h`)

```c
uint32_t zinf_crc32(const uint8_t *data, size_t len);
```

IEEE 802.3 CRC32 (polynomial `0xEDB88320`, 256-entry lookup table). Named `zinf_crc32` to avoid symbol collision with zlib.
