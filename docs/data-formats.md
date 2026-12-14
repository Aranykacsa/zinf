---
id: data-formats
title: Data Formats
sidebar_label: Data Formats
sidebar_position: 4
description: Format v5 alternating checkpoints, typed record streams, timestamps, RAID layout, and legacy v4 reference.
---

# Data Formats

## Sector Layout (512 bytes)

Every data sector written by ZINF shares the same outer envelope:

```
Offset   Size   Field
------   ----   -----
0        1      Header byte:
                  0x82 — Format v5 typed framed record stream (mixed types, optional timestamps)
                  0x81 — Counted single-type sensor records (zero-safe)
                  0x01 — Legacy uncounted sensor records (read-only compatibility)
1        507    Payload (SECTOR_SIZE - HEADER_SIZE - 4)
508      4      CRC32 (uint32 little-endian, covers bytes 0..507)
```

Total: `512 = 1 + 507 + 4` bytes. The CRC32 covers both the header byte and the payload, so header corruption is detected alongside payload corruption.

---

## Format v5 Alternating Checkpoints

Format v5 replaces the single-sector v4 metadata header with **two alternating physical checkpoint sectors** at `log_sector + 0` (Slot A) and `log_sector + 1` (Slot B). Each checkpoint is independently CRC32-protected and carries a 64-bit monotonic generation counter.

```
Offset     Size      Field
------     ----      -----
0          4         Magic bytes: 'Z','I','N','F' (0x5A 0x49 0x4E 0x46)
4          2         Format version: 5 (uint16 LE)
6          2         Flags (uint16 LE):
                       bit 0 = ZINF_CKPT_FLAG_MSG_INLINE   (0x0001)
                       bit 1 = ZINF_CKPT_FLAG_RING_MODE    (0x0002)
                       bit 2 = ZINF_CKPT_FLAG_RING_WRAPPED (0x0004)
8          8         generation       — monotonic commit counter >= 1 (uint64 LE)
16         8         last_sector      — last committed logical LBA (uint64 LE)
24         4         boot_session     — session counter incremented on write open (uint32 LE)
28         4         sector_size      — bytes per sector, e.g. 512 (uint32 LE)
32         8         mirror_offset    — sector stride between RAID mirrors (uint64 LE)
40         8         next_seq         — next global record sequence number (uint64 LE)
48         1         mirror_count     — RAID mirror count (1..MAX_MIRRORS)
49         1         metadata_sectors — total reserved metadata sectors (>= 2, default 4)
50         2         msg_write_pos    — committed message-log byte length (uint16 LE)
52         4         ring_wraps       — monotonic circular wrap count (uint32 LE; 0 in linear mode)
56         8         tail_sector      — oldest valid committed logical LBA when wrapped (uint64 LE; 0 otherwise)
64         S - 68    Inline message log when metadata_sectors == 2 (444 bytes for S=512);
                     zero-filled when metadata_sectors >= 3
S - 4      4         CRC32 over bytes [0 .. S-5] (uint32 LE)
```

### Key Constants (`config.h`)

| Constant | Value | Description |
|---|---|---|
| `META_MAGIC_B0..B3` | `0x5A,0x49,0x4E,0x46` | ASCII `ZINF` magic |
| `META_FORMAT_VER` | `5` | Active on-disk format version |
| `META_FORMAT_VER_V4` | `4` | Legacy format version (read-only in Studio/tools) |
| `ZINF_METADATA_SECTORS` | `4` | Default reserved metadata sectors in `zinf.yaml` |
| `ZINF_CKPT_SLOTS` | `2` | Alternating checkpoint slots (`log_sector+0`, `log_sector+1`) |
| `ZINF_CKPT_HDR_SIZE` | `64` | Fixed header bytes before inline message log |
| `ZINF_CKPT_INLINE_MSG_CAP` | `444` | Inline message-log capacity when `metadata_sectors == 2` |
| `ZINF_CKPT_FLAG_MSG_INLINE` | `0x0001` | Set when message log is stored inline inside checkpoints |
| `ZINF_CKPT_FLAG_RING_MODE` | `0x0002` | Set when volume was formatted for circular overwrite (`zinf_format_ring`) |
| `ZINF_CKPT_FLAG_RING_WRAPPED` | `0x0004` | Set once the circular cursor has wrapped and `tail_sector` is active |

### Optional Circular / Ring Overwrite Mode (Retire-Before-Overwrite)

A Format v5 volume formatted with `zinf_format_ring()` (or `zinf format <dev> --ring`) sets `ZINF_CKPT_FLAG_RING_MODE` in the checkpoint header while remaining 100% backward-compatible with existing linear Format v5 volumes (which leave bytes `52..63` zero).

When a new batch would overwrite previously committed oldest sectors:
1. **Barrier 0 (Retire checkpoint):** ZINF first publishes an alternating checkpoint advancing `tail_sector` past the soon-to-be-overwritten LBAs (setting `ZINF_CKPT_FLAG_RING_WRAPPED`) and calls `driver->sync()`.
2. Only after the retired LBAs are durably outside the active `[tail_sector .. last_sector]` committed range does ZINF overwrite their mirrored data sectors, execute Barrier 1 (`sync`), publish the commit checkpoint (`last_sector`, `next_seq`, `ring_wraps`, `tail_sector`), and execute Barrier 2 (`sync`).

Because no live committed sector is ever modified in place, a power loss at **any** point during wraparound leaves the active checkpoint's committed sector sequence 100% intact and readable in strict chronological order (`[tail_sector .. ring_end]`, then `[metadata_sectors .. last_sector]`).

### Durable Commit Protocol & Power-Loss Recovery

Publishing a durable batch follows a strict two-barrier write-ahead sequence:

1. Write all mirrored data sectors for the batch starting at `last_sector + 1`.
2. **Barrier 1:** Call `driver->sync()` so data sectors reach persistent storage before metadata advances.
3. Write the next checkpoint (`generation + 1`, updated `last_sector` and `next_seq`) into the inactive slot (`1 - active_ckpt_slot`). The previous committed checkpoint in `active_ckpt_slot` remains untouched.
4. **Barrier 2:** Call `driver->sync()` so the new checkpoint reaches persistent storage.
5. Update RAM state (`active_ckpt_slot`, `generation`, `last_sector`, `next_seq`) and acknowledge durable completion.

On restart, `zinf_open()` reads both Slot A and Slot B without modifying the medium. For each slot it validates:
- `ZINF` magic and version `5`
- Full-sector CRC32 over `[0 .. sector_size - 5]`
- Non-zero `generation`, valid `sector_size`, `mirror_count`, `metadata_sectors >= 2`, and `mirror_offset`
- In-range `last_sector` (`>= log_sector + metadata_sectors - 1` and `< log_sector + metadata_sectors + mirror_offset`)

The valid slot with the highest `generation` is selected. If a power loss tore the newest checkpoint write, its CRC fails and ZINF falls back cleanly to the intact prior slot; any uncommitted data written beyond `last_sector` is invisible to readers and safely overwritten by subsequent appends.

### Format v5 Message Log Layout

- **`metadata_sectors >= 3` (default `4`):** Sectors `[log_sector + 2 .. log_sector + metadata_sectors - 1]` form a dedicated message-log region (`(metadata_sectors - 2) * sector_size` bytes; **1,024 bytes** for the default 4 metadata sectors). `save_msg()` writes and syncs the message-log sector first, then advances `msg_write_pos` in the next alternating checkpoint and syncs again.
- **`metadata_sectors == 2` (compact):** Message bytes are copied into `[64 .. sector_size - 5]` (`444` bytes) of the next alternating checkpoint with `ZINF_CKPT_FLAG_MSG_INLINE`, committing atomically with the checkpoint itself.

Use `zinf_msg_log_capacity(ctx)` to query the active capacity at runtime.

---

## Typed Framed Record Stream Sector (`0x82`)

Format v5 writes typed measurements (including mixed types from multiple producers and optional timestamps) inside `0x82` sectors. Complete records are packed sequentially and never split across sector boundaries.

### Payload Header (16 bytes, at sector offset 1..16)

```
Payload Offset   Size   Field
--------------   ----   -----
0                4      boot_session  — session ID of writer (uint32 LE)
4                8      first_seq     — global sequence number of record 0 in this sector (uint64 LE)
12               2      record_count  — number of framed records in this sector (uint16 LE)
14               2      used_bytes    — payload bytes used including this 16-byte header (uint16 LE)
16               ...    Packed records (up to PAYLOAD_SIZE = 507 bytes total; remainder zero-filled)
```

Within a sector, record index `i` (`0 <= i < record_count`) has global log sequence number `seq = first_seq + i`. Sequence numbers advance monotonically across records, batches, and restarts independently of timestamps.

### Per-Record Frame

```
Record Offset    Size        Field
-------------    ----        -----
0                1           type_id   — YAML data_types[].id (1..255)
1                1           flags     — bits [2:0] = time_base (ZINF_TIME_*); bits [7:3] = 0
2                2           wire_len  — byte length of wire_data (uint16 LE)
4                0 or 8      timestamp — uint64 LE (present only if time_base != ZINF_TIME_NONE)
4 or 12          wire_len    wire_data — little-endian serialized struct fields
```

Because every record carries an explicit `wire_len` and the sector carries `record_count`, all-zero measurements are preserved unambiguously and never confused with zero padding.

### Sample Timestamp Time Bases

| Constant | Value | Size | CSV `time_base` | CSV `timestamp` representation |
|---|---|---|---|---|
| `ZINF_TIME_NONE` | `0` | 0 B | `""` (empty) | `""` (empty) |
| `ZINF_TIME_UTC_MS` | `1` | 8 B | `utc_ms` | ISO-8601 UTC (`YYYY-MM-DDTHH:MM:SS.mmmZ`) |
| `ZINF_TIME_BOOT_MS` | `2` | 8 B | `boot_ms` | Unsigned integer milliseconds (distinguished by `boot_session`) |
| `ZINF_TIME_UTC_US` | `3` | 8 B | `utc_us` | ISO-8601 UTC (`YYYY-MM-DDTHH:MM:SS.uuuuuuZ`) |
| `ZINF_TIME_BOOT_US` | `4` | 8 B | `boot_us` | Unsigned integer microseconds (distinguished by `boot_session`) |

---

## Single-Type Counted (`0x81`) and Legacy (`0x01`) Sensor Sectors

`raid_sensor_values()` writes `sensor_t` structs serialized in little-endian order (8 bytes: `float32 temp`, `float32 humidity`) into `0x81` counted sectors:

- Sector offset `0`: `0x81` (`ZINF_HDR_COUNTED_SENSOR`)
- Offsets `1..505`: 1 to 63 complete records, zero-filled after the last record
- Offsets `506..507`: record count (`uint16 LE`, includes all-zero measurements)
- Offsets `508..511`: CRC32

Older images using header `0x01` (`ZINF_HDR_LEGACY_SENSOR`) contain no per-sector record count or batch boundary. Studio still reads `0x01` sectors in read-only mode and emits a legacy compatibility notice explaining that all-zero measurements and cross-sector splits are ambiguous in `0x01` sectors.

Example `sensor_t` wire encoding (`temp = 23.5`, `humidity = 65.0`):

```
hex: 00 00 BC 41   00 00 82 42
     └── 23.5 ──┘  └── 65.0 ──┘
```

---

## Legacy Format v4 Compatibility

Legacy Format v4 stored three 10-byte copy slots `(last_sector, uint16 version)` inside a single sector (`log_sector + 0`, bytes `8..37`) without a CRC, followed by a 983-byte message log across `log_sector + 0` (`[41..511]`) and `log_sector + 1` (`[0..511]`).

- **Embedded firmware (`zinf_open()`):** Rejects legacy Format v4 media with `STORAGE_ERR_UNSUPPORTED_VERSION` (`12`) and **never modifies any bytes on the medium**. Re-formatting requires an explicit `zinf_format()` call.
- **ZINF Studio & host tools (`zinf_open_readonly()`):** Detects Format v4, reconstructs geometry and cursor state without writing to the device, decodes `0x81`/`0x01` sectors, and displays a legacy notice in the UI and export report.

---

## RAID Physical Address Calculation & Allocation Map

Given `mirror_offset = floor((total_sectors - metadata_sectors) / mirror_count)` and logical data sector `L` (`L >= log_sector + metadata_sectors`):

```
physical_sector(L, m) = L + m * mirror_offset    for m in {0 .. mirror_count - 1}
```

### Default Allocation Map (`log_sector = 0`, `metadata_sectors = 4`, `mirror_count = 3`)

```
Sector                      Purpose
------                      -------
0                           Format v5 Checkpoint Slot A (CRC32-protected)
1                           Format v5 Checkpoint Slot B (CRC32-protected)
2 .. 3                      Dedicated message log (1,024 bytes)
4 .. 4 + M - 1              Data sectors, Mirror 0
4 + M .. 4 + 2*M - 1        Data sectors, Mirror 1
4 + 2*M .. 4 + 3*M - 1      Data sectors, Mirror 2
```

Where `M = mirror_offset`. For a 1 MiB card (`2,048` sectors, `metadata_sectors = 4`, `mirror_count = 3`), `M = floor((2048 - 4) / 3) = 681` logical data sectors per mirror.
