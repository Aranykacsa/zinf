---
id: getting-started
title: Getting Started
sidebar_label: Getting Started
sidebar_position: 2
description: Build, install, format a device, and run ZINF for the first time.
---

# Getting Started

## Why ZINF?

Research and data-acquisition systems must record large volumes of measurements in environments where power, memory, and storage reliability are severely constrained — think satellites, polar monitoring stations, or autonomous sensor platforms running without human supervision.

General-purpose filesystems (FAT32, ext4, LittleFS, SPIFFS) are unsuitable here for three reasons:

- **Non-deterministic timing** — garbage collection and journaling introduce unpredictable write latencies that break real-time guarantees.
- **Crash tolerance** — Format v5 alternates between two CRC32-protected checkpoint sectors (`Slot A` ↔ `Slot B`) with two-barrier write-ahead commits, so sudden power loss never corrupts previously committed data or requires offline `fsck`.
- **Unnecessary complexity** — directory trees, permission bits, and large metadata structures waste RAM and flash on microcontrollers.

ZINF is designed around the opposite set of constraints: write latency is bounded by `mirror_count × T_sector_write`, every sector carries a CRC-32, and RAID-1 mirroring with majority voting makes single-sector bit-rot detectable and correctable without any offline repair step.

---

## Install

```bash
git clone <repo-url>
cd zinf
make
sudo make install
```

Installs `zinf` and `zinf-probe` to `/usr/local/bin` and registers the udev rule so ZINF-formatted SD cards are automatically detected when inserted.

**Prerequisites:** GCC (C11), GNU Make, Linux.

---

## Format a Device

```bash
# SD card or USB drive (linear mode — stops with STORAGE_ERR_FULL when full)
sudo zinf format /dev/sdb

# Circular / ring overwrite mode (retire-before-overwrite crash-safe wraparound)
sudo zinf format /dev/sdb --ring

# Image file (useful for testing without hardware)
dd if=/dev/zero of=experiment.img bs=1M count=4 status=none
zinf format experiment.img
```

Both commands explicitly initialize Format v5 metadata (alternating checkpoints + RAID layout) in a single step. Opening an existing card with `zinf_open()` never writes to unformatted, damaged, or legacy Format v4 media — formatting always requires an explicit format call.

---

## Inspect a Device

### Option A: Desktop GUI (Recommended)
Open **ZINF Studio** and select the device in the sidebar (or click **Open Disk Image (.img)** to inspect an image file directly without `losetup`). The **Explorer** tab displays live read-only volume summary cards (format version, linear/ring mode, active checkpoint slot & generation, RAID geometry, and fill progress) plus interactive time-series charts and multi-format export.

### Option B: CLI (Strictly Read-Only)
```bash
zinf info /dev/sdb
```

Output:
```
Device         : /dev/sdb
Format version : v5
Write mode     : linear (stop when full)
Checkpoint     : Slot A (generation=1)
Boot session   : 0
Next sequence  : 0
Sector size    : 512
Payload size   : 507
Metadata sects : 4
Mirrors        : 3
RAID offset    : 2581502
Total sectors  : 7744512
Usable logical : 2581502
Committed      : 0 (first=4, last=3, 0.0%)
Message log    : 0 / 1024 bytes
```

Unformatted or damaged volumes return a non-zero exit code with a clear diagnostic (`ERR_INVALID_FORMAT` or `ERR_CORRUPT`) without modifying any bytes.

### Option C: Headless Exporter CLI (`zinf-export`)
Build `crates/zinf-export` for headless Linux / Raspberry Pi gateways (zero GUI dependencies):
```bash
cargo build --release --manifest-path crates/Cargo.toml -p zinf-export
zinf-export info /dev/sdb --json
zinf-export scrub /dev/sdb
zinf-export export /dev/sdb --schema zinf.yaml --format parquet --layout combined --out dump.parquet
```

---

## Detect ZINF Devices

After `sudo make install`, inserting a ZINF-formatted SD card fires the udev rule automatically. **ZINF Studio** will automatically populate detected devices in the sidebar.

```bash
# Read udev properties (works out of the box after install)
udevadm info /dev/sdb | grep ID_FS
# → ID_FS_TYPE=zinf
# → ID_FS_VERSION=5

# lsblk with udev properties
lsblk --properties-by file,udev -f /dev/sdb
# → NAME  FSTYPE  FSVER ...
# → sdb   zinf    5
```

For standard `lsblk -f` and `blkid` recognition (patches the system `libblkid` with Format v4 + Format v5 Slot A/B fallback detection — takes ~1 min, requires internet):

```bash
sudo make install-blkid
# then:
lsblk -f /dev/sdb        # → FSTYPE=zinf  FSVER=5
blkid /dev/sdb           # → TYPE="zinf" VERSION="5"
```

---

## Write, Scrub, and Export Data

### 1. Write & Scrub via CLI
One-shot sensor write and RAID mirror scrub:
```bash
sudo zinf -d /dev/sdb raid sensor 10 23.5 65.0
sudo zinf scrub /dev/sdb
```

### 2. Inspect, Plot, & Export via Studio or CLI
- **ZINF Studio:** Select the device (or open a `.img` file), click **Inspect** to view interactive time-series charts (with boot-session boundaries and sector-gap bands) and filterable record tables, or click **Export** to save **CSV**, **JSONL**, or **Apache Parquet** in **Combined** or **Per-Type** layouts.
- **CLI:** Run `zinf export /dev/sdb --schema zinf.yaml --format csv --out dump.csv` (delegates to `zinf-export` when installed on `PATH`).

---

## Interactive Shell
For advanced CLI tasks:
```bash
sudo zinf shell /dev/sdb
> help
> info
> raid sensor 50 23.5 65.0
> msg save 42
> scrub
> cfg show
```

---

## Benchmark

```bash
sudo zinf bench /dev/sdb > results.csv
```

Outputs a CSV with throughput and latency columns for a range of payload sizes.
See [Benchmarking](testing/benchmarking.md) for details.

---

## Embedded (STM32F4, RP2350, Raspberry Pi 4, Zephyr RTOS)

A card formatted with `zinf format` (Format v5) can be inserted directly into bare-metal or Zephyr firmware — the on-disk layout is identical. See the [Embedded Porting Guide](embedded-porting.md) for one-line CMake/Make/Zephyr integration, pin-configurable shared-SPI drivers, and asynchronous logging examples.

---

## Uninstall

```bash
sudo make uninstall
```

---

## Full Example (loopback test without hardware)

```bash
# Build
make

# Create and format a test image
dd if=/dev/zero of=test.img bs=1M count=8 status=none
./src/zinf format test.img

# Confirm ZINF Format v5 magic
od -A x -t x1 test.img | head -1
# → 000000 5a 49 4e 46 05 00 ...

# Attach as loop device and verify detection
sudo losetup -f --show test.img     # → /dev/loopN
sudo udevadm trigger --action=add /dev/loopN && sudo udevadm settle
udevadm info /dev/loopN | grep ID_FS
# → ID_FS_TYPE=zinf
# → ID_FS_VERSION=5

# Cleanup
sudo losetup -d /dev/loopN
```
