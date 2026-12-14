---
id: intro
title: ZINF — Zinf is not FAT
sidebar_label: Introduction
sidebar_position: 1
slug: /
description: Lightweight RAID-mirrored, power-loss-durable data logging library for bare-metal, Zephyr RTOS, and Linux systems.
---

# ZINF — Zinf is not FAT

ZINF is a lightweight, RAID-mirrored, power-loss-durable data logging library for bare-metal microcontrollers, Zephyr RTOS, and Linux systems. It provides redundant persistent storage with CRC32 integrity, alternating Format v5 checkpoints, optional circular/ring overwrite mode, fixed-workspace asynchronous logging, zero-heap embedded readback, card hot-swap helpers, mixed typed measurement streams, a headless Rust exporter (`zinf-export`), and desktop inspection via ZINF Studio.

Source code: [github.com/Aranykacsa/zinf](https://github.com/Aranykacsa/zinf)  
Documentation: [zinf.zalanvdsz.hu](https://zinf.zalanvdsz.hu)

ZINF was deployed in production on the **Mimike-II Rev-I CanSat** (Juhász Jenő Szakkollégium CosMIK group, 2025), collecting UV intensity, 9-axis accelerometer, temperature, and GNSS data during high-altitude balloon flights.

## Key Features

- **Format v5 power-loss durability & ring mode** — alternating CRC32-protected checkpoint sectors (`Slot A` ↔ `Slot B`) with two-barrier write-ahead commits (`sync` data → write checkpoint → `sync` checkpoint), plus backward-compatible circular overwrite (`zinf_format_ring()`) with retire-before-overwrite crash safety
- **Non-destructive open, explicit format & hot-swap** — `zinf_open()` never writes to media; non-ZINF, corrupted, and legacy v4 media stay bit-for-bit intact; clean removable-card lifecycle via `zinf_close_ctx()`, `zinf_remount()`, `zinf_logger_reopen()`, and `zinf_media_poll()`
- **Fixed-workspace async logger & embedded readback** — zero `malloc`, bounded ISR-safe `zinf_submit()`, separate RAM acceptance vs. durable completion, flush isolation, bare-metal incremental `zinf_process()`, multi-threaded Zephyr worker thread, and zero-heap `zinf_reader_*` cursor (`zinf_reader_seek_seq()`) for BLE/LoRa/UART telemetry offload
- **Mixed record types & optional timestamps** — single external `zinf.yaml` schema supporting multiple typed structs (with UB-free `<type>_to_wire()` and `<type>_from_wire()`), UTC/boot timestamps in milliseconds or microseconds, and boot-session tracking across restarts
- **One-line build integration** — `add_subdirectory(zinf)` (CMake), `include zinf/zinf.mk` (Make), and `ZEPHYR_EXTRA_MODULES` (Zephyr RTOS)
- **Pin-configurable & shared-SPI-bus drivers** — STM32F4 bare-metal, RP2350 (Pico SDK), Raspberry Pi 4 (`spidev` + GPIO CS), Zephyr SPI + `k_mutex`, and hardened Linux block driver (loopback, RPi4 `mmcblk`, SATA/NVMe SSDs with 4Kn alignment & `fsync`)
- **RAID-1 mirroring & CRC32 integrity** — configurable mirror count (default 3) with majority voting and explicit `zinf_scrub()` / `zinf_scrub_volume()` repair
- **Shared Rust Core, Headless CLI & ZINF Studio** — shared `crates/zinf-core` decoder powering both the headless `zinf-export` CLI and ZINF Studio (Tauri 2 + Svelte 5 + TailwindCSS v4 + shadcn-svelte), with interactive time-series charts (boot-session & gap markers) and **CSV**, **JSONL**, and **Apache Parquet** exports in **Combined** and **Per-Type** layouts

## Documentation

| Document | Description |
|---|---|
| [Developer Guide](developer-guide.md) | Storage commits, sector framing, CSV export, and local verification |
| [Backlog](backlog.md) | Review findings, embedded integration requirements, design decisions, and work log |
| [Getting Started](getting-started.md) | Build, install, format a device, and first run |
| [Embedded Porting Guide](embedded-porting.md) | One-line CMake/Make/Zephyr integration, shared SPI buses, and bare-metal/RTOS patterns |
| [ZINF Studio Guide](studio-usage.md) | Explorer (shadcn UI, interactive charts, CSV/JSONL/Parquet), Configurator, SDK, and headless `zinf-export` |
| [Architecture](architecture.md) | Layer design, Format v5 barriers, ring retire-before-overwrite, async FSM, and RAID layout |
| [API Reference](api-reference.md) | Public lifecycle, ring format, async logger, embedded readback, hot-swap, Zephyr, and recovery APIs |
| [Data Formats](data-formats.md) | Format v5 alternating checkpoints, `0x82` typed sectors, timestamps, and legacy v4 |
| [Drivers](drivers.md) | `driver_t` interface, Linux 4Kn/fsync, SPI SD core, target drivers, and RAM fault mock |
| [Configuration](configuration.md) | Multi-type `zinf.yaml`, codegen, `zinf_ctx_t`, and error codes |
| [Testing Overview](testing/test.md) | Unit tests, power-loss matrix, Renode E2E suite, fault injection, and benchmarks |

## Repository Layout

```
zinf/
├── CMakeLists.txt          # One-line CMake integration (add_subdirectory)
├── zinf.mk                 # One-line GNU Make integration (include zinf/zinf.mk)
├── zephyr/                 # Zephyr RTOS module (module.yml, Kconfig, zinf_zephyr.{h,c})
├── examples/               # Bare-metal Make/CMake, Linux block, and Zephyr app examples
├── crates/
│   ├── zinf-core/          # Shared Rust decoder, volume inspector, scrubber & CSV/JSONL/Parquet exporter
│   └── zinf-export/        # Headless CLI binary (scan, info, scrub, export)
├── src/
│   ├── include/zinf.h      # Umbrella public header
│   ├── apps/               # Linux CLI / benchmark (zinf_main.c)
│   ├── config/             # Generated config.h / config.c from zinf.yaml
│   ├── core/
│   │   ├── api/            # Volume lifecycle, ring format, sync writes, readback cursor, scrub
│   │   ├── async/          # Fixed-workspace ISR/RTOS async logger & card hot-swap monitor
│   │   ├── storage/        # Format v5 checkpoints, ring planner, 0x82 framing, RAID engine
│   │   └── helper/         # CRC32 + driver_t interface
│   ├── drivers/
│   │   ├── linux/          # Block device driver (loop, mmcblk, SATA/NVMe 4Kn, fsync)
│   │   ├── sd/             # SPI SD/SDHC/SDXC core (CMD9 CSD, CMD13 sync, shared bus)
│   │   ├── targets/        # Pin-configurable STM32F4, RP2350, and Raspberry Pi 4 drivers
│   │   ├── mock/           # RAM driver with volatile cache, power-loss & torn-write hooks
│   │   └── embedded/       # Compilable stub template
│   └── platform/           # platform_linux.c / platform_embedded.c
├── tests/                  # C unit/durable/ring/readback/hot-swap/pthread tests + Renode E2E suite
├── tools/                  # zinf_gen.py, zinf-probe.c, udev rules, libblkid v4/v5 prober
├── zinf-studio/            # Tauri 2 + Svelte 5 + TailwindCSS + shadcn-svelte desktop application
├── zinf.yaml               # Master configuration (Format v5, metadata_sectors: 4)
└── docs/                   # Documentation
```

## Quick Start

```bash
# Build Linux CLI and probe
make -C src all probe

# Run C unit, durability, ring power-loss, readback, hot-swap, and async test suite
make -C tests clean all run

# Format a test image (linear or circular ring mode) and inspect it read-only
dd if=/dev/zero of=test.img bs=1M count=8 status=none
./src/zinf format test.img          # or: ./src/zinf format test.img --ring
./src/zinf info test.img
./src/zinf scrub test.img

# Export headlessly to CSV, JSONL, or Apache Parquet
cargo run --manifest-path crates/Cargo.toml -p zinf-export -- \
  export test.img --schema zinf.yaml --format parquet --out test.parquet
```

See [Getting Started](getting-started.md) for Linux usage or [Embedded Porting Guide](embedded-porting.md) for MCU / Zephyr integration.
