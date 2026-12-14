---
id: configuration
title: Configuration
sidebar_label: Configuration
sidebar_position: 5
description: Compile-time constants, zinf.yaml multi-type schema, codegen, and zinf_ctx_t field reference.
---

# Configuration

## Master Schema (`zinf.yaml`)

`zinf.yaml` (or a project-specific YAML passed via `ZINF_YAML` / `CONFIG_ZINF_YAML_PATH`) is the single source of truth shared between firmware code generation and ZINF Studio decoding:

```yaml
zinf:
  sector_size:      512   # bytes per sector (power of 2, 64–65536)
  mirror_count:     3     # default RAID mirror count (1..MAX_MIRRORS)
  header_size:      1     # header bytes at start of each data sector
  metadata_sectors: 4     # >= 2 (2 checkpoints + dedicated message-log sectors)
  max_bad_sectors:  64    # RAM bad-sector blacklist capacity (1–255)

  data_types:
    - name: env_t
      id: 1               # optional unique type ID 1..255 (defaults to 1-based index)
      fields:
        - { name: temp,     type: float }
        - { name: humidity, type: float }
    - name: imu_t
      id: 2
      fields:
        - { name: ax,       type: int16_t }
        - { name: ay,       type: int16_t }
        - { name: az,       type: int16_t }
        - { name: status,   type: uint16_t }
```

### Supported Wire Field Types

`float`, `double`, `uint8_t`, `int8_t`, `uint16_t`, `int16_t`, `uint32_t`, `int32_t`, `uint64_t`, `int64_t` (Studio also accepts shorthand aliases `u8`, `i8`, `u16`, `i16`, `u32`, `i32`, `u64`, `i64`).

### Running the Code Generator

```bash
python3 tools/zinf_gen.py zinf.yaml src/config/
```

When integrating ZINF into an external application via CMake (`ZINF_YAML`), Make (`ZINF_YAML`), or Zephyr (`CONFIG_ZINF_YAML_PATH`), code generation runs automatically into the build directory without modifying the ZINF repository.

For every entry `<name>` in `data_types`, `zinf_gen.py` generates:
- `ZINF_TYPE_<NAME>_ID` — numeric type ID (`1..255`, validated unique)
- `ZINF_TYPE_<NAME>_WIRE_SIZE` — packed little-endian byte size (validated against `ZINF_TYPED_MAX_WIRE_SIZE`)
- `typedef struct <name> { ... } <name>;`
- `size_t <name>_to_wire(uint8_t *out, const <name> *s);`
- `bool <name>_from_wire(const uint8_t *in, size_t in_len, <name> *out);`

---

## Compile-Time Constants (`config.h`)

### Sector & Metadata Geometry

| Constant | Default | Description |
|---|---|---|
| `SECTOR_SIZE` | `512` | Block device sector size in bytes |
| `HEADER_SIZE` | `1` | Header bytes per data sector |
| `PAYLOAD_SIZE` | `507` | `SECTOR_SIZE - HEADER_SIZE - 4` |
| `RAID_MIRRORS` | `3` | Default compile-time mirror count |
| `ZINF_METADATA_SECTORS` | `4` | Reserved metadata sectors (`>= 2`) |
| `MAX_MIRRORS` | `5` | Hard upper bound on `mirror_count` |
| `MAX_BAD_SECTORS` | `64` | Bad-sector blacklist capacity in `zinf_ctx_t` |
| `META_FORMAT_VER` | `5` | Active on-disk format version |
| `META_FORMAT_VER_V4` | `4` | Legacy format version (read-only in Studio) |

### Typed Stream & Timestamp Constants

| Constant | Value | Description |
|---|---|---|
| `ZINF_HDR_TYPED_RECORDS` | `0x82` | Format v5 typed framed record stream sector |
| `ZINF_HDR_COUNTED_SENSOR` | `0x81` | Counted single-type sensor sector |
| `ZINF_HDR_LEGACY_SENSOR` | `0x01` | Legacy uncounted sensor sector |
| `ZINF_TYPED_MAX_WIRE_SIZE` | `479` | Max wire payload for one timestamped record (`507 - 16 - 4 - 8`) |
| `ZINF_TIME_NONE` | `0` | No timestamp |
| `ZINF_TIME_UTC_MS` | `1` | UTC milliseconds since Unix epoch |
| `ZINF_TIME_BOOT_MS` | `2` | Elapsed milliseconds since boot |
| `ZINF_TIME_UTC_US` | `3` | UTC microseconds since Unix epoch |
| `ZINF_TIME_BOOT_US` | `4` | Elapsed microseconds since boot |

---

## Runtime Context (`zinf_ctx_t`)

All runtime state is encapsulated in `zinf_ctx_t` — no mutable library globals are required:

```c
typedef struct zinf_ctx_t {
    struct driver_t *driver;
    uint32_t         sector_size;      /* bytes per sector (default SECTOR_SIZE) */
    uint8_t          mirror_count;     /* number of RAID mirrors                 */
    uint8_t          metadata_sectors; /* sectors reserved for metadata (>= 2)   */
    uint64_t         mirror_offset;    /* sectors between mirror copies          */
    uint64_t         log_sector;       /* LBA of Checkpoint Slot A (default 0)   */
    uint64_t         raid_offset;      /* runtime-computed mirror spacing        */
    /* bad-sector blacklist — RAM only; rebuilt via zinf_scrub() at startup */
    uint64_t         bad_sectors[MAX_BAD_SECTORS];
    uint8_t          bad_sector_count;
    /* Format v5 runtime checkpoint state */
    uint16_t         format_version;   /* 5 for v5, 4 for legacy v4, 0 = unset   */
    uint8_t          active_ckpt_slot; /* 0 or 1 for alternating checkpoints     */
    uint8_t          is_open;          /* 1 after zinf_open or zinf_format       */
    uint64_t         generation;       /* monotonic v5 checkpoint generation     */
    uint64_t         last_sector;      /* cached last committed logical LBA      */
    uint64_t         next_seq;         /* next global record sequence number     */
    uint32_t         boot_session;     /* current write boot session ID          */
    uint16_t         msg_write_pos;    /* committed message log byte length      */
    uint16_t         ckpt_flags;       /* active Format v5 checkpoint flags      */
    uint32_t         ring_wraps;       /* circular overwrite wrap counter        */
    uint64_t         tail_sector;      /* oldest valid LBA when ring wrapped     */
} zinf_ctx_t;
```

Call `zinf_ctx_init_defaults(ctx)` after setting `ctx->driver` (or call `setup_storage(ctx)` which initializes the driver, loads defaults, and computes `mirror_offset` from `driver->total_sectors`).

---

## Return Codes

### Storage Return Codes (`config.h`)

| Constant | Value | Meaning |
|---|---|---|
| `STORAGE_OK` | `0` | Success |
| `STORAGE_ERR_PARAM` | `1` | Invalid argument (NULL pointer, out-of-range length/ID) |
| `STORAGE_ERR_DRIVER` | `2` | Driver initialization, read, write, or sync error |
| `STORAGE_ERR_LOG_FULL` | `3` | Message log capacity exhausted |
| `STORAGE_ERR_UNRECOVERABLE` | `4` | All mirrors failed CRC or no majority found |
| `STORAGE_WARN_DEGRADED` | `5` | Non-fatal: commit succeeded on >= 1 mirror but fewer than `mirror_count` |
| `STORAGE_ERR_FULL` | `6` | Medium capacity or mirror boundary reached; existing data preserved |
| `STORAGE_ERR_INVALID_FORMAT` | `7` | Medium does not contain a recognizable ZINF volume (untouched) |
| `STORAGE_ERR_CORRUPT` | `8` | Recognizable ZINF volume, but both checkpoints are invalid/corrupt (untouched) |
| `STORAGE_ERR_QUEUE_FULL` | `9` | Async RAM workspace full; caller retains data ownership |
| `STORAGE_ERR_CLOSED` | `10` | Async logger is closing or closed |
| `STORAGE_ERR_NOT_OPEN` | `11` | Context has not been opened (`zinf_open`) or formatted (`zinf_format`) |
| `STORAGE_ERR_UNSUPPORTED_VERSION` | `12` | Recognizable ZINF header with legacy/unsupported version (e.g. v4 on embedded `zinf_open`); medium untouched |
| `STORAGE_ERR_EOF` | `13` | Embedded readback cursor (`zinf_reader_next` / `zinf_reader_seek_seq`) reached end of committed records |

### Driver Return Codes (`driver.h`)

| Constant | Value | Meaning |
|---|---|---|
| `DRIVER_OK` | `0` | Success |
| `DRIVER_ERR_IO` | `1` | Block read, write, or sync I/O failure |
| `DRIVER_ERR_INIT` | `2` | Device open or card initialization failure |
| `DRIVER_ERR_PARAM` | `3` | Invalid driver parameter |

---

## Visual Configuration (ZINF Studio)

ZINF Studio's **Configurator** tab provides bidirectional editing of `zinf.yaml` (visual sliders/schema editor synced with raw YAML) and invokes `tools/zinf_gen.py` to regenerate `src/config/config.h` and `src/config/config.c`.
