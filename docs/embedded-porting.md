---
id: embedded-porting
title: Embedded Porting & Integration Guide
sidebar_label: Embedded Porting
sidebar_position: 8
description: One-line CMake, Make, and Zephyr integration, pin-configurable drivers, shared SPI buses, and bare-metal/RTOS examples.
---

# Embedded Porting & Integration Guide

ZINF is designed to drop into a bare-metal or Zephyr firmware project via **one symlink** (or git submodule) to a ZINF checkout and **one build-file line**, without manually listing ZINF source files or include paths.

> **Production & verification history:** ZINF's first deployment ran on an **ATSAMD21G18AU** (ARM Cortex-M0+) aboard the Mimike-II Rev-I CanSat (2025). Format v5 and the fixed-workspace async logger are verified end-to-end on ARM Cortex-M4 (`STM32F4`) across both bare-metal and Zephyr RTOS v4.0.0 in Renode with a shared SPI bus and power-loss interruption recovery.

---

## 1. One-Line Integration

First, link or vendor a ZINF checkout inside your firmware repository:

```bash
ln -s /path/to/zinf zinf
```

### Option A — CMake (`CMakeLists.txt`)

```cmake
set(ZINF_YAML   "${CMAKE_CURRENT_SOURCE_DIR}/my_schema.yaml")
set(ZINF_DRIVER "stm32f4")   # sd | stm32f4 | rp2350 | rpi4 | linux | ram | none
add_subdirectory(zinf)

target_link_libraries(my_firmware PRIVATE zinf)
```

Setting `ZINF_YAML` automatically runs `tools/zinf_gen.py` into the build directory (`${CMAKE_CURRENT_BINARY_DIR}/zinf_config`) without modifying the ZINF checkout. You can also link explicit library targets directly (`zinf::core`, `zinf::sd`, `zinf::stm32f4`, `zinf::rp2350`, `zinf::rpi4_spi`, `zinf::linux`, `zinf::ram`).

See complete working examples in [examples/baremetal_cmake/](../examples/baremetal_cmake/).

### Option B — GNU Make (`Makefile`)

```makefile
ZINF_DRIVER := stm32f4
ZINF_YAML   := my_schema.yaml
include zinf/zinf.mk
```

`zinf.mk` automatically generates `config.h`/`config.c` into `build/zinf_config` when `ZINF_YAML` is set, appends `ZINF_SRCS` to `SRCS`, and appends `ZINF_INCLUDES` to `CFLAGS` (set `ZINF_MANUAL := 1` if you prefer referencing `$(ZINF_SRCS)` and `$(ZINF_CFLAGS)` yourself).

See complete working examples in [examples/baremetal_make/](../examples/baremetal_make/) and [examples/linux_block/](../examples/linux_block/).

### Option C — Zephyr RTOS Module

Point Zephyr at the ZINF checkout (which provides `zephyr/module.yml`, `zephyr/Kconfig`, and `zephyr/CMakeLists.txt`) with one line in your application's `CMakeLists.txt` (before `find_package(Zephyr)`):

```cmake
list(APPEND ZEPHYR_EXTRA_MODULES "${CMAKE_CURRENT_SOURCE_DIR}/zinf")
```

Enable ZINF and your schema in `prj.conf`:

```ini
CONFIG_SPI=y
CONFIG_GPIO=y
CONFIG_ZINF=y
CONFIG_ZINF_SD_SPI=y
CONFIG_ZINF_ASYNC_WORKER=y
CONFIG_ZINF_YAML_PATH="${CMAKE_CURRENT_SOURCE_DIR}/my_schema.yaml"
CONFIG_ZINF_WORKER_STACK_SIZE=2048
CONFIG_ZINF_WORKER_PRIORITY=7
# On STM32 targets using manual GPIO chip-select for SD cards:
CONFIG_SPI_STM32_USE_HW_SS=n
```

See the complete multi-threaded, shared-SPI-bus Zephyr application in [examples/zephyr_app/](../examples/zephyr_app/).

---

## 2. Bare-Metal Execution Model (Option A: Nonblocking Submit + Main-Loop `zinf_process`)

In bare-metal firmware, ISRs or sensor callbacks submit measurements without blocking, and the main loop drives storage I/O one bounded step at a time:

```c
#include "zinf.h"
#include "stm32f4_spi_sd.h"

static uint8_t g_workspace[1024];  /* Application chooses RAM budget */
static zinf_logger_t g_logger;
static zinf_stm32f4_spi_bus_t g_spi_bus;

/* Short IRQ-masking hooks if ISRs call zinf_submit() */
static uint32_t my_irq_lock(void *c)   { (void)c; uint32_t k = __get_PRIMASK(); __disable_irq(); return k; }
static void     my_irq_unlock(void *c, uint32_t k) { (void)c; __set_PRIMASK(k); }

static void on_batch_done(const zinf_batch_result_t *res, void *user) {
    (void)user;
    if (res->state == ZINF_BATCH_COMMITTED) {
        /* Durable through Barrier 2 */
    } else if (res->status == STORAGE_ERR_FULL) {
        /* Medium full — existing committed data is intact */
    }
}

void my_sensor_isr(void) {
    imu_t s = { .ax = 11, .ay = 22, .az = 983, .status = 3 };
    uint8_t wire[ZINF_TYPE_IMU_T_WIRE_SIZE];
    imu_t_to_wire(wire, &s);

    zinf_timestamp_t ts = { .time_base = ZINF_TIME_BOOT_MS, .value = get_uptime_ms() };
    (void)zinf_submit(&g_logger, ZINF_TYPE_IMU_T_ID, wire, sizeof(wire), &ts, NULL);
}

int main(void) {
    /* 1. Initialize pin-configurable SPI SD driver */
    zinf_stm32f4_spi_cfg_t spi_cfg = {
        .spi_base     = ZINF_STM32F4_SPI1_BASE,
        .apb_clock_hz = 16000000u,
        .spi_af       = 5u,
        .sck_port     = ZINF_STM32F4_GPIOA, .sck_pin  = 5u,
        .miso_port    = ZINF_STM32F4_GPIOA, .miso_pin = 6u,
        .mosi_port    = ZINF_STM32F4_GPIOA, .mosi_pin = 7u,
        .cs_port      = ZINF_STM32F4_GPIOA, .cs_pin   = 4u,
    };
    zinf_stm32f4_sd_init(&g_spi_bus, &spi_cfg);

    /* 2. Probe card capacity (CMD9 CSD) & open existing Format v5 log non-destructively */
    zinf_ctx_t ctx = { 0 };
    ctx.driver = &sd_driver;
    if (setup_storage(&ctx) != STORAGE_OK) { /* handle card init error */ }

    uint8_t rc = zinf_open(&ctx);
    if (rc == STORAGE_ERR_INVALID_FORMAT) {
        /* Explicit format required on fresh/disposable media only! */
        rc = zinf_format(&ctx);
    }
    if (rc != STORAGE_OK) { /* do NOT overwrite corrupt or legacy media implicitly */ }

    /* 3. Start fixed-workspace async logger */
    zinf_logger_cfg_t lcfg = {
        .ctx            = &ctx,
        .workspace      = g_workspace,
        .workspace_size = sizeof(g_workspace),
        .on_complete    = on_batch_done,
        .lock_ops       = { .irq_lock = my_irq_lock, .irq_unlock = my_irq_unlock },
    };
    zinf_logger_init(&g_logger, &lcfg);

    /* 4. Main loop: process at most 1 sector write or 1 sync barrier per iteration */
    for (;;) {
        if (zinf_has_work(&g_logger)) {
            zinf_process(&g_logger);
        }
        /* Periodic flush or shutdown trigger */
        if (shutdown_requested()) {
            zinf_close(&g_logger); /* drains all accepted batches before power-off/card removal */
            break;
        }
    }
}
```

---

## 3. Multi-Threaded Zephyr Execution Model

With `CONFIG_ZINF_SD_SPI=y` and `CONFIG_ZINF_ASYNC_WORKER=y`, Zephyr runs a background worker thread and synchronizes the shared SPI bus with a `k_mutex`:

```c
#include "zinf_zephyr.h"

static uint8_t g_workspace[2048];
static struct k_mutex g_spi_bus_mutex;
static zinf_zephyr_sd_bus_t g_sd_bus;
static zinf_zephyr_logger_t g_zlog;

/* In main(): */
k_mutex_init(&g_spi_bus_mutex);
ZINF_ZEPHYR_SD_INIT_DT_CS(&g_sd_bus, DT_NODELABEL(spi1), &g_sd_cs, 4000000u, &g_spi_bus_mutex);

zinf_ctx_t ctx = { .driver = &sd_driver };
setup_storage(&ctx);
zinf_open(&ctx);

zinf_zephyr_logger_init(&g_zlog, &ctx, g_workspace, sizeof(g_workspace), on_complete, NULL);

/* Multiple producer threads and ISRs can now concurrently call: */
zinf_submit(&g_zlog.logger, ZINF_TYPE_ENV_T_ID, wire, sizeof(wire), &ts, NULL);
zinf_zephyr_spi_transfer_sensor(&g_sd_bus, &g_sensor_cs, tx, rx, sizeof(tx));

/* Orderly shutdown before reboot or card removal: */
zinf_zephyr_logger_close(&g_zlog);
```

---

## 4. Target-Specific Notes

- **STM32F4:** Uses `zinf_stm32f4_sd_init()` (zero HAL dependencies) or Zephyr `stm32f4_disco` with `CONFIG_SPI_STM32_USE_HW_SS=n` when driving CS via GPIO.
- **RP2350 (Pico SDK):** Link `zinf::rp2350` together with `hardware_spi` and `hardware_gpio`, and call `zinf_rp2350_sd_init(&bus, &cfg)`.
- **Raspberry Pi 4:**
  - For an SD card wired to SPI header pins (`spidev` + GPIO CS), link `zinf::rpi4_spi` and call `zinf_rpi4_sd_init(&bus, &cfg)`.
  - For block devices (`/dev/mmcblk*`, USB drives, loopback `/dev/loop*`, SATA/NVMe SSDs), link `zinf::linux` and use `linux_driver` / `linux_driver_init_instance()`.
- **Media Replacement, Hot-Swap & Power Loss:** For orderly shutdown before removing media, call `zinf_close(&logger)` followed by `zinf_close_ctx(&ctx)`. For removable-card devices with a card-detect GPIO, use `zinf_media_monitor_init()` + `zinf_media_poll()` (which automatically closes/deinitializes on card removal and calls `zinf_remount()` + `zinf_logger_reopen()` on insertion while preserving your static workspace). Unexpected power loss during writes, ring retire-before-overwrite, or checkpoint updates leaves all previously acknowledged batches intact in Format v5; call `zinf_open()` on restart to resume seamlessly in a new `boot_session`.

---

## 5. Circular Ring Mode, Telemetry Offload & Card Hot-Swap Patterns

### Circular / Ring Overwrite Mode
Format long-running unattended loggers with `zinf_format_ring(&ctx)` instead of `zinf_format(&ctx)`. Once full, ZINF automatically publishes a Barrier-0 retire checkpoint before overwriting the oldest sectors, preserving crash safety without returning `STORAGE_ERR_FULL`:

```c
if (zinf_open(&ctx) == STORAGE_ERR_INVALID_FORMAT) {
    zinf_format_ring(&ctx); /* circular overwrite with retire-before-overwrite safety */
}
```

### Embedded Telemetry Offload (`zinf_reader_*`)
Stream committed records over BLE, LoRa, Wi-Fi, or UART without heap allocation, resuming cleanly after disconnects using `zinf_reader_seek_seq()`:

```c
zinf_reader_t reader;
zinf_record_view_t rec;
if (zinf_reader_init(&reader, &ctx) == STORAGE_OK &&
    zinf_reader_seek_seq(&reader, last_acked_seq + 1u) == STORAGE_OK) {
    while (zinf_reader_next(&reader, &rec) == STORAGE_OK) {
        if (rec.type_id == ZINF_TYPE_ENV_T_ID) {
            env_t sample;
            if (env_t_from_wire(rec.wire, rec.wire_len, &sample)) {
                send_telemetry_frame(rec.seq, rec.boot_session, &sample);
            }
        }
    }
}
```

### Removable-Card Hot-Swap Polling
```c
zinf_media_monitor_t mon;
zinf_media_monitor_init(&mon, &ctx, &g_logger, read_card_detect_pin, NULL,
                        /* auto_format_if_blank = */ false, ZINF_FMT_LINEAR);

/* Periodically from main loop / low-priority thread (NOT ISR): */
switch (zinf_media_poll(&mon)) {
case ZINF_MEDIA_REMOVED:    /* logger closed & SD driver deinited */ break;
case ZINF_MEDIA_INSERTED:   /* card remounted & logger reopened   */ break;
case ZINF_MEDIA_INSERT_ERR: /* inspect mon.last_status            */ break;
default: break;
}
```

---

## 6. Verification in Renode

The repository includes an automated Renode + Studio acceptance and power-loss test suite in [tests/renode/](../tests/renode/) covering:
1. Non-destructive `zinf_open()` against pre-populated non-ZINF and damaged Format v5 images (verified by byte-for-byte SHA256).
2. Bare-metal STM32F4 firmware (with IRQ submission, shared SPI sensor, queue saturation, and flush isolation) → persistent SD handoff → multi-threaded Zephyr RTOS v4.0.0 append → ZINF Studio export verification in both Combined and Per-Type CSV layouts.
3. Three-stage power-loss interruption in Renode (during data writes, data sync barrier, and torn checkpoint publication) followed by reboot, recovery, append, and Studio verification.
