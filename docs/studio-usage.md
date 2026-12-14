---
id: studio-usage
title: ZINF Studio & Headless Exporter Guide
sidebar_label: ZINF Studio
sidebar_position: 9
description: Explorer (TailwindCSS + shadcn-svelte, interactive time-series charts, CSV/JSONL/Parquet export, ring volumes), Configurator, SDK Generator, and headless zinf-export CLI.
---

# ZINF Studio & Headless Exporter Guide

ZINF Studio is the desktop application for inspecting, plotting, exporting, and verifying ZINF storage media, editing `zinf.yaml` schemas, and generating C driver integration scaffolds. All decoding, scrubbing, and exporting logic lives in the shared [`crates/zinf-core`](../crates/zinf-core/) Rust crate, which also powers the standalone headless [`zinf-export`](../crates/zinf-export/) CLI.

---

## 1. Explorer Tab

### Hardware & Media Sidebar
- **Detected Devices:** Lists ZINF block devices (SD cards, loop devices, USB drives, SATA/NVMe SSDs) with Format version (`v5` / legacy `v4`) and write-mode (`Ring` / `Linear`) badges. Probing checks both Sector 0 (Slot A) and Sector 1 (Slot B fallback) so devices survive torn-A power cuts.
- **Open Disk Image (`.img`):** Open raw `.img` / `.bin` / `.raw` disk images directly without `losetup`.
- **Preview Offline CSV:** Inspect previously exported CSV files without hardware attached.

### Volume Summary Cards
Selecting any device or image performs a strictly read-only `inspect_volume()` call and displays:
- **Format Version & Write Mode:** Format v5 (Linear or Ring with wrap count) or legacy Format v4.
- **Checkpoint State:** Active slot (`A`/`B`), monotonic generation counter, current boot session, and next global sequence number.
- **RAID Geometry & Fill Progress:** Mirror count, sector size, metadata sectors, mirror offset, committed vs. usable sectors, and LBA span.

### Interactive Time-Series Charts
Click **Inspect** (live in-memory decode) or **Export** to decode committed records and explore them visually:
- **Multi-Series Plotting:** Auto-discovers numeric fields across all record types with interactive color-coded series toggles.
- **X-Axis Selector:** Switch between global log sequence (`#seq`) and sample timestamps.
- **Boot-Session Markers:** Vertical dashed markers (`S1`, `S2`, …) clearly separate restarts across the timeline.
- **Sector-Gap Markers:** Unreadable logical sector ranges appear as shaded red warning bands so partial reads are immediately visible.
- **Interactive Zoom & Inspection:** Drag horizontally across the plot to zoom, use Zoom In / Zoom Out / Reset buttons, and hover anywhere for a live readout of `#seq`, LBA, boot session, record type, formatted timestamp, and exact numeric values.

### Multi-Format & Dual-Layout Export (CSV, JSONL, Apache Parquet)
Studio decodes both linear and wrapped ring Format v5 volumes (plus legacy Format v4 / `0x81` / `0x01` sectors) using the project's external `zinf.yaml` schema:

- **Formats:**
  - **CSV** (`.csv`): Spreadsheet-ready text export with ISO-8601 UTC timestamps and boot-session columns.
  - **JSONL** (`.jsonl`): Newline-delimited JSON objects with native numeric field types (`seq`, `sector`, `index`, `boot_session`, `record_type`, `time_base`, `timestamp`, `fields`).
  - **Apache Parquet** (`.parquet`): Snappy-compressed columnar Parquet files with strongly typed Arrow columns (`UInt64`, `UInt32`, `Float32`, `Float64`, `Int64`, `Utf8`) ready for Pandas, Polars, DuckDB, or Spark.
- **Layouts:**
  - **Combined:** One file in strict chronological log order with a `record_type` column and union of all schema fields (null/empty for inapplicable fields).
  - **Per-Type:** One file per YAML record type (`<base>_<type>.<ext>`), carrying only that type's columns plus the shared global `seq`, `sector`, `index`, `boot_session`, `time_base`, and `timestamp`.

### Integrity Verification (Scrubbing)
Click **Scrub** to run `zinf_scrub_volume()` across all committed sectors (handling both linear and wrapped ring volumes) and view `Healthy`, `Repaired`, `Unrecoverable`, and `Repair Failed` badges.

---

## 2. Headless CLI Exporter (`zinf-export`)

For Raspberry Pi, headless Linux gateways, or scripted data pipelines without a GUI, build `zinf-export` directly from `crates/zinf-export` (zero Tauri/GTK dependencies):

```bash
cargo build --release --manifest-path crates/Cargo.toml -p zinf-export

# Scan block devices
zinf-export scan [--json]

# Read-only volume metadata
zinf-export info /dev/sdX [--json]

# Verify & repair RAID mirrors
zinf-export scrub /dev/sdX [--json]

# Export to CSV, JSONL, or Apache Parquet (combined or per_type)
zinf-export export /dev/sdX --schema zinf.yaml --format parquet --layout combined --out dump.parquet
zinf-export export /dev/sdX --schema zinf.yaml --format jsonl   --layout per_type --out dump.jsonl
zinf-export export /dev/sdX --schema zinf.yaml --format csv     --layout combined --out dump.csv
```

When `zinf-export` is installed on `PATH`, `zinf export ...` from the C CLI forwards directly to `zinf-export export ...`.

---

## 3. Configurator Tab

Bidirectional visual and raw YAML editing of `zinf.yaml` using shadcn-svelte Cards, Sliders, Inputs, Selects, and Tabs:
- Configure `mirror_count`, `sector_size`, `metadata_sectors` (default `4`), `header_size`, and `max_bad_sectors`.
- Define multiple `data_types` with explicit unique `id` (`1..255`) and wire fields (`float`, `double`, `int8_t..int64_t`, `uint8_t..uint64_t`).
- Click **Save YAML & Regenerate C API** to write `zinf.yaml` and invoke `tools/zinf_gen.py`.

---

## 4. SDK Generator Tab

Generates starter C driver integration packages with compile-time guards and one-click clipboard copy.

---

## Technical Details

- **Desktop Stack:** Tauri 2 (Rust + `zinf-core`) + Svelte 5 + TailwindCSS v4 + shadcn-svelte (`bits-ui` v2 + `lucide-svelte`).
- **UI Primitives:** Located in `zinf-studio/src/lib/components/ui/` (`button`, `badge`, `card`, `alert`, `input`, `textarea`, `label`, `separator`, `progress`, `slider`, `tabs`, `select`, `table`).
