---
id: drivers
title: Drivers
sidebar_label: Drivers
sidebar_position: 7
description: The driver_t interface, hardened Linux block driver, SPI SD card core, pin-configurable target drivers, Zephyr SPI backend, and RAM fault driver.
---

# Drivers

## The `driver_t` Interface (`core/helper/driver.h`)

All storage backends implement the `driver_t` struct:

```c
typedef struct driver_t {
    const char *name;
    uint32_t    sector_size;
    uint64_t    total_size_bytes;
    uint64_t    total_sectors;

    void *ctx;

    int  (*init)(driver_t *self);
    void (*deinit)(driver_t *self);

    int (*read_block)(driver_t *self, uint64_t lba, uint8_t *buf);
    int (*write_block)(driver_t *self, uint64_t lba, const uint8_t *buf);

    /* Optional multi-sector transfers (NULL if unused) */
    int (*read_blocks)(driver_t *self, uint64_t lba, uint8_t *buf, uint32_t count);
    int (*write_blocks)(driver_t *self, uint64_t lba, const uint8_t *buf, uint32_t count);

    /* Durability barrier — required for Format v5 power-loss guarantees */
    int (*sync)(driver_t *self);
} driver_t;
```

All LBAs are 64-bit (`uint64_t`). Format v5 calls `driver->sync(driver)` twice per linear batch commit (Barrier 1 after mirrored data writes; Barrier 2 after checkpoint publication), plus an upfront Barrier 0 after publishing a retire checkpoint when overwriting old sectors in circular/ring mode.

---

## Linux Block Driver (`drivers/linux/linux_driver.{c,h}`)

Supports:
- **Linux loopback devices** (`/dev/loop*`) and regular disk image files
- **Raspberry Pi 4 block devices** (`/dev/mmcblk*`, USB mass storage)
- **SATA and NVMe SSDs** (`/dev/sd*`, `/dev/nvme*`), including **4Kn (4096-byte logical sector) drives**

### Key Durability & Alignment Features

- **Hardware sector probing (`BLKSSZGET`):** Queries the device's physical/logical sector size at `init()` and aligns bounce buffers to `max(4096, phys_sector_size)` (required for `O_DIRECT` on NVMe/SATA SSDs).
- **4Kn read-modify-write (RMW):** When ZINF's 512-byte sector is written to a 4096-byte logical sector drive, `linux_driver` transparently reads the enclosing aligned hardware block, patches the 512-byte slice, and writes the full aligned block back.
- **`O_DIRECT` with safe fallback:** Opens with `O_RDWR | O_DIRECT` to bypass the kernel page cache; automatically falls back to `O_RDWR` on filesystems that reject `O_DIRECT` (e.g. `tmpfs`, `EINVAL`/`EOPNOTSUPP`).
- **Explicit durability barrier (`linux_sync`):** Calls `fsync(fd)` and returns `DRIVER_ERR_IO` on failure, ensuring data and checkpoints flush past OS/drive caches.
- **Multi-instance support:** Use `linux_driver_init_instance(driver_t *drv, linux_ctx_t *ctx, const char *path)` to operate multiple independent Linux devices in one process, or use the global `linux_driver` + `linux_driver_set_path(path)` convenience API.

---

## SPI SD Card Core (`drivers/sd/sd_driver.{c,h}`)

Hardware-agnostic SPI-mode SD / SDHC / SDXC driver supporting shared SPI buses.

### SPI Operations Interface

```c
typedef void *spi_handle_t;

typedef struct sd_spi_ops_t {
    void    (*cs_set)(spi_handle_t h, int active);                  /* required: active=1 asserts CS */
    uint8_t (*xfer)  (spi_handle_t h, uint8_t tx);                  /* required: 1-byte full-duplex  */
    void    (*tx_buf)(spi_handle_t h, const uint8_t *b, size_t n);  /* optional bulk TX              */
    void    (*rx_buf)(spi_handle_t h, uint8_t *b, size_t n);        /* optional bulk RX (sends 0xFF) */

    /* Optional shared SPI bus & clock hooks */
    void    (*bus_lock)(spi_handle_t h);                            /* acquire shared SPI bus        */
    void    (*bus_unlock)(spi_handle_t h);                          /* release shared SPI bus        */
    void    (*set_speed)(spi_handle_t h, uint32_t hz);              /* 400 kHz init -> run clock     */
} sd_spi_ops_t;
```

### Protocol Capabilities

- **Initialization & capacity (`CMD0`, `CMD8`, `ACMD41`, `CMD58`, `CMD16`, `CMD9`):**
  - Automatically handles SDHC/SDXC block addressing and SDSC byte addressing (`CMD16` sets 512B block length for SDSC).
  - Reads the Card-Specific Data register via **`CMD9` (SEND_CSD)** for both CSD v1.0 (SDSC) and CSD v2.0 (SDHC/SDXC) and populates `sd_driver.total_sectors` and `sd_driver.total_size_bytes`.
- **Durability barrier (`sd_sync`):** Waits for card busy release (`MISO == 0xFF`) and verifies zero error status via **`CMD13` (SEND_STATUS)** before returning `DRIVER_OK`.
- **Shared SPI bus safety:** Every command sequence acquires `bus_lock`, holds SD CS low across the transaction, deasserts SD CS, clocks a trailing `0xFF` byte so the card releases MISO, and releases `bus_unlock` on every exit path.

---

## Pin-Configurable Target Drivers (`drivers/targets/`)

Pre-built SPI SD drivers with pin configuration, clock switching, and companion sensor-transfer helpers for shared SPI buses:

### 1. STM32F4 Bare-Metal (`stm32f4_spi_sd.{h,c}`)

Zero vendor HAL dependencies — directly configures STM32F4 RCC, GPIO alternate functions, and SPI1/SPI2/SPI3 registers. Verified in Renode (`stm32f4_discovery`) sharing SPI1 between an SD card (`PA4`) and a companion SPI sensor (`PC4`).

```c
zinf_stm32f4_spi_cfg_t cfg = {
    .spi_base     = ZINF_STM32F4_SPI1_BASE,
    .apb_clock_hz = 16000000u,
    .spi_af       = 5u,
    .sck_port     = ZINF_STM32F4_GPIOA, .sck_pin  = 5u,
    .miso_port    = ZINF_STM32F4_GPIOA, .miso_pin = 6u,
    .mosi_port    = ZINF_STM32F4_GPIOA, .mosi_pin = 7u,
    .cs_port      = ZINF_STM32F4_GPIOA, .cs_pin   = 4u,
    .bus_lock     = my_lock,
    .bus_unlock   = my_unlock,
};
zinf_stm32f4_sd_init(&bus, &cfg);
zinf_stm32f4_spi_init_cs(ZINF_STM32F4_GPIOC, 4u); /* companion sensor */
```

Use `zinf_stm32f4_spi_transfer_device(&bus, port, pin, tx, rx, len)` to talk to sensors sharing the SPI bus.

### 2. RP2350 / Raspberry Pi Pico 2 (`rp2350_spi_sd.{h,c}`)

Uses Pico SDK `hardware_spi` and `hardware_gpio` with configurable `spi_port`, `pin_miso`, `pin_mosi`, `pin_sck`, `pin_cs`, `init_baud_hz` (default 400 kHz), `run_baud_hz` (default 12 MHz), optional `bus_lock`/`bus_unlock`, and `zinf_rp2350_spi_transfer_device()`.

### 3. Raspberry Pi 4 Linux Userspace SPI (`rpi4_spi_sd.{h,c}`)

Uses `/dev/spidevX.Y` (`SPI_NO_CS` so multi-byte SD frames hold CS continuously) and Linux GPIO chardev (`/dev/gpiochip0`, configurable BCM GPIO line for CS), plus optional `bus_lock`/`bus_unlock` (e.g. `pthread_mutex`) and `zinf_rpi4_spi_transfer_device()`. For Raspberry Pi 4 block devices (`/dev/mmcblk*`), use `linux_driver` directly.

### 4. Zephyr RTOS SPI Backend (`zephyr/zinf_zephyr.{h,c}`)

Enabled by `CONFIG_ZINF_SD_SPI=y`. Uses Zephyr's `spi_transceive()` (`SPI_HOLD_ON_CS` with split 400 kHz init and run-speed `spi_config` structs) and manual `gpio_dt_spec` CS control with a shared `struct k_mutex *bus_mutex`. Provides `ZINF_ZEPHYR_SD_INIT_DT_CS()` and `zinf_zephyr_spi_transfer_sensor()`.

---

## Mock / RAM Driver (`drivers/mock/ram_driver.{c,h}`)

In-memory block device for host tests, ASan/UBSan verification, and power-loss simulation.

### Key Test & Fault-Injection Helpers

| Function | Purpose |
|---|---|
| `ram_driver_set_capacity(sectors)` | Configure capacity (call before `init`) |
| `ram_driver_set_cache_mode(int enabled)` | Buffer writes in a volatile cache until `ram_sync()` flushes them to durable backing store |
| `ram_driver_power_loss()` | Discard all unsynced volatile writes (simulates sudden power cut) |
| `ram_driver_fail_on_write(n, torn_bytes)` | Fail the `n`-th write (optionally persisting a torn prefix of `torn_bytes` bytes) |
| `ram_driver_fail_on_sync(n, flush_first)` | Fail the `n`-th `sync()` call (before or after flushing volatile cache) |
| `ram_driver_reset_faults()` | Clear write/sync fault injection counters |
| `ram_driver_corrupt(lba, off, val)` | Flip/overwrite a specific byte directly in backing store |
| `ram_driver_drop_buffer()` | Wipe backing store to zeros |

---

## Implementing a New Driver

Copy `src/drivers/embedded/embedded_driver.c` as a starting template and implement `init` (populating `sector_size`, `total_sectors`, `total_size_bytes`), `deinit`, `read_block`, `write_block`, and `sync`. No changes to the storage engine or async logger are needed.
