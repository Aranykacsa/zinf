# ZINF — Minimalist filesystem for IoT and embedded systems

ZINF (Zinf Is Not FAT) is a lightweight, RAID-mirrored, power-loss-durable data logging library for bare-metal microcontrollers, Zephyr RTOS, and Linux systems.

## Key Features
- **Format v5 Power-Loss Durability & Optional Ring Mode:** Alternating CRC32-protected checkpoint sectors (`Slot A` ↔ `Slot B`) with two-barrier write-ahead commits (`sync` data → write checkpoint → `sync` checkpoint), plus backward-compatible circular overwrite mode (`zinf_format_ring()`) with retire-before-overwrite crash safety.
- **Non-Destructive Open, Explicit Format & Card Hot-Swap:** `zinf_open()` never writes to media; non-ZINF, corrupted, and legacy Format v4 cards remain bit-for-bit untouched. Creating a log requires `zinf_format()` / `zinf_format_ring()`. Clean removable-media lifecycle via `zinf_close_ctx()`, `zinf_remount()`, `zinf_logger_reopen()`, and `zinf_media_poll()`.
- **Fixed-Workspace Async Logger & Embedded Readback:** Zero `malloc`, bounded ISR-safe `zinf_submit()`, separate RAM acceptance vs. durable completion, flush boundary isolation, bare-metal single-step `zinf_process()`, multi-threaded Zephyr worker, and zero-heap `zinf_reader_*` cursor (with `zinf_reader_seek_seq()`) for MCU telemetry offload over BLE/LoRa/UART.
- **Mixed Record Types & Optional Timestamps:** Single external `zinf.yaml` schema supporting multiple typed structs (with generated UB-free `<type>_to_wire()` and `<type>_from_wire()`), UTC or boot-relative timestamps in milliseconds or microseconds, and boot-session tracking across restarts.
- **RAID-1 Mirroring & CRC32 Integrity:** Configurable mirror count (default 3) with per-sector CRC32, majority voting, and explicit `zinf_scrub()` / `zinf_scrub_volume()` repair.
- **One-Line Integration & Shared-SPI Drivers:** `add_subdirectory(zinf)` (CMake), `include zinf/zinf.mk` (Make), and `ZEPHYR_EXTRA_MODULES` (Zephyr RTOS), with pin-configurable shared-SPI drivers for **STM32F4**, **RP2350**, **Raspberry Pi 4** (`spidev` + GPIO CS), **Zephyr SPI**, plus a hardened Linux block driver (loopback, RPi4 `mmcblk`, SATA/NVMe SSDs with 4Kn alignment & `fsync`).
- **Shared Rust Core, Headless CLI & ZINF Studio:** Shared `crates/zinf-core` decoder powering both the headless `zinf-export` CLI and the **ZINF Studio** desktop GUI (Tauri 2 + Svelte 5 + TailwindCSS + shadcn-svelte), featuring interactive time-series charts with boot-session & gap markers and **CSV**, **JSONL**, and **Apache Parquet** exports in both **Combined** and **Per-Type** layouts.

---

## 1. One-Line Embedded Integration

Symlink or vendor a checkout of ZINF at `zinf/` in your project:

### CMake (`CMakeLists.txt`)
```cmake
set(ZINF_YAML   "${CMAKE_CURRENT_SOURCE_DIR}/my_schema.yaml")
set(ZINF_DRIVER "stm32f4")   # sd | stm32f4 | rp2350 | rpi4 | linux | ram | none
add_subdirectory(zinf)
target_link_libraries(my_app PRIVATE zinf)
```

### GNU Make (`Makefile`)
```makefile
ZINF_DRIVER := stm32f4
ZINF_YAML   := my_schema.yaml
include zinf/zinf.mk
```

### Zephyr RTOS (`CMakeLists.txt` + `prj.conf`)
```cmake
list(APPEND ZEPHYR_EXTRA_MODULES "${CMAKE_CURRENT_SOURCE_DIR}/zinf")
```
```ini
CONFIG_ZINF=y
CONFIG_ZINF_SD_SPI=y
CONFIG_ZINF_ASYNC_WORKER=y
CONFIG_ZINF_YAML_PATH="${CMAKE_CURRENT_SOURCE_DIR}/my_schema.yaml"
```

### Minimal Firmware Usage (Bare-Metal Async)
```c
#include "zinf.h"
#include "stm32f4_spi_sd.h"

static uint8_t g_workspace[1024];
static zinf_logger_t g_logger;
static zinf_ctx_t g_ctx;
static zinf_stm32f4_spi_bus_t g_spi_bus;

void setup_and_log(void) {
    /* 1. Initialize pin-configurable SPI SD driver */
    zinf_stm32f4_sd_init(&g_spi_bus, &my_spi_cfg);

    /* 2. Probe SD capacity (CMD9) and open existing Format v5 volume non-destructively */
    g_ctx.driver = &sd_driver;
    setup_storage(&g_ctx);
    uint8_t rc = zinf_open(&g_ctx);
    if (rc == STORAGE_ERR_INVALID_FORMAT) {
        /* Explicit format only on fresh/disposable media */
        rc = zinf_format(&g_ctx);
    }

    /* 3. Initialize fixed-workspace async logger */
    zinf_logger_cfg_t cfg = {
        .ctx            = &g_ctx,
        .workspace      = g_workspace,
        .workspace_size = sizeof(g_workspace),
        .on_complete    = my_on_complete,
    };
    zinf_logger_init(&g_logger, &cfg);

    /* 4. Nonblocking submit (safe in ISRs/threads) + main-loop progress */
    uint8_t wire[ZINF_TYPE_ENV_T_WIRE_SIZE];
    env_t_to_wire(wire, &sample);
    zinf_timestamp_t ts = { .time_base = ZINF_TIME_BOOT_MS, .value = uptime_ms() };
    zinf_submit(&g_logger, ZINF_TYPE_ENV_T_ID, wire, sizeof(wire), &ts, NULL);

    while (zinf_has_work(&g_logger)) {
        zinf_process(&g_logger); /* at most 1 sector write or 1 sync barrier */
    }
    zinf_close(&g_logger);       /* drains all accepted batches before power-off */
}
```

See runnable examples in [examples/baremetal_make/](examples/baremetal_make/), [examples/baremetal_cmake/](examples/baremetal_cmake/), [examples/linux_block/](examples/linux_block/), and [examples/zephyr_app/](examples/zephyr_app/).

---

## 2. ZINF Studio Installation

ZINF Studio is a cross-platform Tauri 2 + Svelte 5 desktop application for researchers and developers.

### Prerequisites
- **Bun** (JavaScript runtime)
- **Rust & Cargo** (via `rustup`)
- **Linux Build Tools & Tauri Dependencies**:
  - **Fedora:**
    ```bash
    sudo dnf install webkit2gtk4.1-devel gtk3-devel glib2-devel librsvg2-devel openssl-devel libappindicator-gtk3-devel
    ```
  - **Ubuntu/Debian:** `libgtk-3-dev libwebkit2gtk-4.1-dev libsoup-3.0-dev libjavascriptcoregtk-4.1-dev librsvg2-dev`

### Build and Install

**Important:** Do NOT run the build process as `root` (avoid `sudo make install-studio`).

```bash
# On Linux distributions using FUSE 3 (e.g. Fedora 40+):
APPIMAGE_EXTRACT_AND_RUN=1 make install-studio
```

---

## 3. Linux CLI, Headless Exporter & Testing

```bash
# Build Linux CLI & probe
make -C src all probe
./src/zinf format /dev/sdX [--ring]
./src/zinf info /dev/sdX
./src/zinf scrub /dev/sdX

# Build & run headless Rust inspector / CSV+JSONL+Parquet exporter (zero GUI deps)
cargo build --release --manifest-path crates/Cargo.toml -p zinf-export
./crates/target/release/zinf-export info /dev/sdX
./crates/target/release/zinf-export export /dev/sdX --schema zinf.yaml --format parquet --layout combined --out dump.parquet

# Run host C test suite (2,867 assertions: CRC, Format v5, ring retire-before-overwrite, readback, hot-swap, async, pthread)
make -C tests clean all run

# Run shared Rust crate & Studio Rust integration tests (CSV, JSONL, Parquet, ring-wrapped, mixed types, legacy v4)
cargo test --manifest-path crates/Cargo.toml --workspace
cd zinf-studio/src-tauri && cargo test --lib

# Run Renode bare-metal -> Zephyr -> Studio + 3-stage power-loss acceptance suite
python3 tests/renode/run_acceptance.py
```

---

## Repository Structure

```
zinf/
├── CMakeLists.txt      # One-line CMake integration (add_subdirectory)
├── zinf.mk             # One-line GNU Make integration (include zinf/zinf.mk)
├── zephyr/             # Zephyr RTOS module (Kconfig, CMakeLists.txt, zinf_zephyr.{h,c})
├── examples/           # Bare-metal Make/CMake, Linux block, and Zephyr RTOS examples
├── crates/
│   ├── zinf-core/      # Shared Rust decoder, volume inspector, scrubber & CSV/JSONL/Parquet exporter
│   └── zinf-export/    # Headless CLI binary (scan, info, scrub, export)
├── src/
│   ├── include/zinf.h  # Umbrella public header
│   ├── core/
│   │   ├── api/        # Lifecycle (format/open/remount), sync writes, readback cursor, scrub
│   │   ├── async/      # Fixed-workspace ISR/RTOS async logger & card hot-swap monitor
│   │   ├── storage/    # Format v5 alternating checkpoints, ring planner, 0x82 framing, RAID engine
│   │   └── helper/     # CRC32 & driver_t interface
│   ├── drivers/        # SD SPI core, targets (STM32F4/RP2350/RPi4), Linux 4Kn, RAM mock
│   └── config/         # Generated config.h / config.c (from zinf.yaml)
├── zinf-studio/        # Tauri 2 + Svelte 5 + TailwindCSS + shadcn-svelte desktop application
├── tools/              # udev rules, zinf_gen.py, zinf-probe, libblkid-zinf
├── tests/              # Unit, durability, power-loss, ring, readback, hot-swap & Renode E2E tests
└── docs/               # Technical documentation & backlog
```

## Documentation
- [Documentation Index](docs/index.md)
- [Getting Started](docs/getting-started.md)
- [Architecture](docs/architecture.md)
- [API Reference](docs/api-reference.md)
- [Data Formats (v5 & Legacy v4)](docs/data-formats.md)
- [Drivers](docs/drivers.md)
- [Embedded Porting & Integration Guide](docs/embedded-porting.md)
- [ZINF Studio Guide](docs/studio-usage.md)
- [Developer Guide](docs/developer-guide.md)
- [Testing Overview](docs/testing/test.md)
- [Backlog & Work Log](docs/backlog.md)
