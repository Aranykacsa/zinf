---
id: studio-usage
title: ZINF Studio Guide
sidebar_label: ZINF Studio
sidebar_position: 9
description: Explorer (Format v5 & legacy v4, mixed types, dual CSV layouts, boot sessions, timestamps), Configurator, and SDK Generator.
---

# ZINF Studio Usage Guide

ZINF Studio is the desktop application for extracting, inspecting, and verifying ZINF-formatted storage media, editing `zinf.yaml` schemas, and generating MCU integration code.

---

## 1. Explorer Tab

The Explorer is the primary interface for hardware data extraction, mixed-type decoding, and RAID integrity verification.

### Hardware Sidebar
- **Connected Devices:** Lists detected ZINF-formatted block devices and images (SD cards, loop devices, USB drives, SSDs).
- **Format Version Badge:** Displays the detected volume version (**v5** or legacy **v4**). Detection checks both alternating Format v5 checkpoints (`log_sector + 0` and `log_sector + 1`), so devices remain discoverable even if a power cut tore Slot A.
- **Refresh:** Re-scans connected hardware.

### CSV Layout Selection & Live Extraction

Studio decodes every record using the project's external `zinf.yaml` schema (`data_types[].id` and field definitions) via a strictly read-only open (`zinf_open_readonly`):

1. Select a device from the sidebar.
2. Choose the **CSV Export Layout**:
   - **Combined CSV:** One `.csv` file in strict global log order (`seq`, `sector`, `index`, `boot_session`, `record_type`, `time_base`, `timestamp`, followed by the union of fields across all defined YAML types, leaving inapplicable fields empty).
   - **Per-Type CSVs:** One `.csv` file per record type (e.g. `<base>_env_t.csv`, `<base>_imu_t.csv`), each containing only that type's fields alongside the shared global `seq` number, `sector`, `index`, `boot_session`, `time_base`, and `timestamp`.
3. Click **[ Extract Data ]** and select a destination path.
4. Studio streams decoded rows to disk and populates up to 1,000 rows in the preview table (`Seq`, `Session`, `Type`, `Timestamp`, and decoded fields).

### Timestamps & Boot Sessions
- **Absent timestamp (`ZINF_TIME_NONE`):** Both `time_base` and `timestamp` are left empty (`""`). Log sequence numbers (`seq`) remain strictly monotonic independently of timestamps.
- **UTC timestamps (`utc_ms`, `utc_us`):** Formatted as ISO-8601 UTC (`YYYY-MM-DDTHH:MM:SS.mmmZ` or `.uuuuuuZ`).
- **Boot-relative timestamps (`boot_ms`, `boot_us`):** Exported as numeric integers alongside the integer `boot_session` column, distinguishing elapsed times across restarts (e.g. bare-metal Session 1 vs. Zephyr Session 2). In the Explorer preview table, boot-relative timestamps are prefixed with their session (`S1:50ms`, `S2:50ms`).

### Partial Exports & Legacy Compatibility
- **Unreadable sectors:** If all mirrors of a logical sector are unreadable or fail CRC, Studio records the skipped logical sector range in the partial-export notice and continues exporting subsequent readable sectors.
- **Format v4 & legacy `0x01` sectors:** Studio remains backwards-compatible with legacy Format v4 images and `0x81`/`0x01` sensor sectors. Counted (`0x81`) and typed (`0x82`) sectors preserve all-zero measurements accurately; legacy `0x01` sectors display a compatibility notice flagging ambiguous padding/boundaries.

### Offline Preview
Click **[ Load Offline CSV ]** in the Explorer's empty state to inspect a previously exported `.csv` file without hardware attached.

### Integrity Verification (Scrubbing)
Click **[ Verify Integrity ]** to run `zinf_scrub()` across all committed data sectors, repairing single-mirror faults and reporting `Healthy`, `Repaired`, `Unrecoverable`, and `Repair Failed` counts.

---

## 2. Configurator Tab

Manages `zinf.yaml` with bidirectional visual and raw YAML editing:
- Configure `mirror_count`, `sector_size`, `metadata_sectors` (default `4` for Format v5), `header_size`, and `max_bad_sectors`.
- Add and edit multiple `data_types` structs (each with a unique `id` `1..255` and typed wire fields: `float`, `double`, `u8`/`i8`, `u16`/`i16`, `u32`/`i32`, `u64`/`i64`).
- Click **[ Regenerate C API ]** to save `zinf.yaml` and run `tools/zinf_gen.py`.

---

## 3. SDK Generator Tab

Generates starter integration templates with compile-time `#error` checklist guards and includes a desktop sandbox for validating sensor parsing logic before flashing hardware.

---

## Technical Details

- **Platform:** Tauri 2 (Rust) + Svelte 5 + Tailwind 4 + C11 ZINF core FFI.
- **Aesthetic / Typography:** Retro Creamy light theme with JetBrains Mono.
