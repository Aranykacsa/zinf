---
id: intro
title: ZINF — Zinf is not FAT
sidebar_label: Introduction
sidebar_position: 1
slug: /
description: Lightweight RAID-mirrored, power-loss-durable data logging library for bare-metal, Zephyr RTOS, and Linux systems.
---

# ZINF — Zinf is not FAT

ZINF is a lightweight, RAID-mirrored, power-loss-durable data logging library for bare-metal microcontrollers, Zephyr RTOS, and Linux systems. It provides redundant persistent storage with CRC32 integrity, alternating Format v5 checkpoints, fixed-workspace asynchronous logging, mixed typed measurement streams, and desktop extraction via ZINF Studio.

Source code: [github.com/Aranykacsa/zinf](https://github.com/Aranykacsa/zinf)  
Documentation: [zinf.zalanvdsz.hu](https://zinf.zalanvdsz.hu)

ZINF was deployed in production on the **Mimike-II Rev-I CanSat** (Juhász Jenő Szakkollégium CosMIK group, 2025), collecting UV intensity, 9-axis accelerometer, temperature, and GNSS data during high-altitude balloon flights.

## Key Features

- **Format v5 power-loss durability** — alternating CRC32-protected checkpoint sectors (`Slot A` ↔ `Slot B`) with two-barrier write-ahead commits (`sync` data → write checkpoint → `sync` checkpoint)
- **Non-destructive open & explicit format** — `zinf_open()` never writes to media; non-ZINF, corrupted, and legacy v4 media stay bit-for-bit intact
- **Fixed-workspace async logger** — zero `malloc`, bounded ISR-safe `zinf_submit()`, separate RAM acceptance vs. durable completion, flush isolation, bare-metal incremental `zinf_process()`, and multi-threaded Zephyr worker thread
- **Mixed record types & optional timestamps** — single external `zinf.yaml` schema supporting multiple typed structs, UTC/boot timestamps in milliseconds or microseconds, and boot-session tracking across restarts
- **One-line build integration** — `add_subdirectory(zinf)` (CMake), `include zinf/zinf.mk` (Make), and `ZEPHYR_EXTRA_MODULES` (Zephyr RTOS)
- **Pin-configurable & shared-SPI-bus drivers** — STM32F4 bare-metal, RP2350 (Pico SDK), Raspberry Pi 4 (`spidev` + GPIO CS), Zephyr SPI + `k_mutex`, and hardened Linux block driver (loopback, RPi4 `mmcblk`, SATA/NVMe SSDs with 4Kn alignment & `fsync`)
- **RAID-1 mirroring & CRC32 integrity** — configurable mirror count (default 3) with majority voting and explicit scrub/repair
- **ZINF Studio (Desktop GUI)** — read-only Format v5 + legacy v4 extraction with **Combined** and **Per-Type** CSV layouts, YAML schema editor, and SDK generator

## Documentation

| Document | Description |
|---|---|
| [Developer Guide](developer-guide.md) | Storage commits, sector framing, CSV export, and local verification |
| [Backlog](backlog.md) | Review findings, embedded integration requirements, design decisions, and work log |
| [Getting Started](getting-started.md) | Build, install, format a device, and first run |
| [Embedded Porting Guide](embedded-porting.md) | One-line CMake/Make/Zephyr integration, shared SPI buses, and bare-metal/RTOS patterns |
| [ZINF Studio Guide](studio-usage.md) | Explorer (dual CSV layouts, timestamps, sessions), Configurator, and SDK tabs |
| [Architecture](architecture.md) | Layer design, Format v5 barriers, async FSM, and RAID layout |
| [API Reference](api-reference.md) | Public lifecycle, async logger, synchronous, Zephyr, and recovery APIs |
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
├── src/
│   ├── include/zinf.h      # Umbrella public header
│   ├── apps/               # Linux CLI / benchmark (zinf_main.c)
│   ├── config/             # Generated config.h / config.c from zinf.yaml
│   ├── core/
│   │   ├── api/            # Volume lifecycle, synchronous writes/reads, scrub/recover
│   │   ├── async/          # Fixed-workspace ISR/RTOS asynchronous durable logger
│   │   ├── storage/        # Format v5 checkpoints, 0x82 framing, RAID engine
│   │   └── helper/         # CRC32 + driver_t interface
│   ├── drivers/
│   │   ├── linux/          # Block device driver (loop, mmcblk, SATA/NVMe 4Kn, fsync)
│   │   ├── sd/             # SPI SD/SDHC/SDXC core (CMD9 CSD, CMD13 sync, shared bus)
│   │   ├── targets/        # Pin-configurable STM32F4, RP2350, and Raspberry Pi 4 drivers
│   │   ├── mock/           # RAM driver with volatile cache, power-loss & torn-write hooks
│   │   └── embedded/       # Compilable stub template
│   └── platform/           # platform_linux.c / platform_embedded.c
├── tests/                  # C unit/durable/async/pthread tests + Renode E2E suite
├── tools/                  # zinf_gen.py, zinf-probe.c, udev rules, libblkid patch
├── zinf-studio/            # Tauri 2 + Svelte 5 desktop application
├── zinf.yaml               # Master configuration (Format v5, metadata_sectors: 4)
└── docs/                   # Documentation
```

## Quick Start

```bash
# Build Linux CLI and probe
make -C src all probe

# Run C unit, durability, power-loss, and async test suite
make -C tests clean all run

# Format a test image (explicit Format v5)
dd if=/dev/zero of=test.img bs=1M count=8 status=none
./src/zinf_cli format test.img
```

See [Getting Started](getting-started.md) for Linux usage or [Embedded Porting Guide](embedded-porting.md) for MCU / Zephyr integration.
