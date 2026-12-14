---
id: test-overview
title: Testing Overview
sidebar_label: Overview
sidebar_position: 1
description: All ZINF test suites at a glance — unit tests, fault injection, CLI, and benchmark.
---

# Testing

## 1. Unit + fault-injection tests (no hardware needed)

```bash
cd tests
make -B run
```

Runs **37 tests (2,867 assertions)** across four suites — no loop device, no sudo needed. Also supports AddressSanitizer and UndefinedBehaviorSanitizer:

```bash
make -C tests clean all run CC="gcc -fsanitize=address,undefined -fno-omit-frame-pointer"
```

Two image files are created and cleaned up automatically under `/var/tmp/`. For the larger CSV-driven integration suite see [Section 2](#2-csv-fault-injection-test-suite-no-hardware-needed), and for full emulated STM32F4 bare-metal + Zephyr + Studio + power-loss testing see [Section 8](#8-renode-bare-metal-zephyr-power-loss--studio-acceptance-suite).

| Suite | File | Count | Covers |
|---|---|---|---|
| CRC | `test_crc.c` | 5 | `zinf_crc32()` correctness and bit sensitivity |
| Storage | `test_storage.c` | 8 | Write/read round-trip, message log, metadata versioning, wraparound |
| Fault | `test_fault.c` | 15 | Bitflip recovery, torn write, majority voting, **blacklist**, **health-check**, **recover**, **scrub** |
| Durable v5, Ring & Async | `test_durable_async.c` | 9 | Non-destructive open/format, alternating checkpoints & range checks, **20-case linear power-loss matrix**, **ring wraparound & 5-stage retire-before-overwrite power-loss matrix**, **embedded readback & `seek_seq` + gap skipping**, **card hot-swap / remount monitor**, async queue saturation/flush isolation/storage-full, mock SPI SD CSD & shared bus, 4-thread pthread producer/worker concurrency |

### Fault test breakdown

| Test | What it checks |
|---|---|
| `fault_single_mirror_bitflip` | Corrupt mirror 0 → `raid_read` falls back to mirror 1 |
| `fault_torn_write_mirror0` | Zero second half of mirror 0 sector → recovers from mirror 1 |
| `fault_all_mirrors_bad` | Both mirrors corrupt → `STORAGE_ERR_UNRECOVERABLE` |
| `fault_majority_voting_3mirrors` | 3 mirrors, 1 bad → majority wins |
| `fault_metadata_partial_corruption` | 2 of 3 metadata copy slots corrupt → third slot wins |
| `blacklist_mark_and_check` | `zinf_mark_bad_sector` / `zinf_is_bad_sector` basic round-trip |
| `blacklist_overflow` | Fill to `MAX_BAD_SECTORS` → next mark returns `STORAGE_ERR_PARAM` |
| `blacklist_clear` | Mark sectors, `zinf_clear_bad_sectors`, verify none remain |
| `check_sector_all_ok` | Write → `zinf_check_sector` → `valid_count == 2`, both `ZINF_MIRROR_OK` |
| `check_sector_one_corrupt` | Corrupt mirror 0 → `zinf_check_sector` → `status[0] == ZINF_MIRROR_CRC_FAIL` |
| `check_sector_blacklisted_mirror` | Blacklist mirror 0 LBA → `status[0] == ZINF_MIRROR_BLACKLIST` |
| `recover_repairs_bad_mirror` | Corrupt mirror 0 → `zinf_recover_sector` → both mirrors OK after |
| `recover_unrecoverable` | All mirrors corrupt → `STORAGE_ERR_UNRECOVERABLE` + both LBAs blacklisted |
| `write_skips_blacklisted_mirror` | Blacklist mirror 0 LBA → `raid_sensor_values` returns `STORAGE_WARN_DEGRADED`, mirror 0 untouched |
| `scrub_range` | Write 4 sectors, corrupt 2 → `zinf_scrub` → `repaired=2, healthy=2, unrecoverable=0` |

---

## 2. CSV fault-injection test suite (no hardware needed)

```bash
cd tests
make csv          # standard run
make csv-fuzz     # extended fuzz run
```

Runs a matrix of fault scenarios drawn from three sources — no loop device, no sudo needed. Results are written to an Excel workbook with colour-coded pass/fail rows, per-mirror status cells, and four embedded charts. See [fault-testing.md](fault-testing.md) for the full reference.

| Command | Scenarios | Runs | Output |
|---|---|---|---|
| `make csv` | 80 fixed + 42 edge + 50 fuzz = 172 | ×1 fixed, ×1 edge, ×3 fuzz | `fault_results.xlsx` |
| `make csv-fuzz` | 80 fixed + 42 edge + 100 fuzz = 222 | ×1 fixed, ×1 edge, ×5 fuzz | `fault_results_fuzz.xlsx` |

**Prerequisite:** `libxlsxwriter-devel` must be installed before building `run_fault_csv`.

```bash
sudo dnf install libxlsxwriter-devel   # Fedora
```

---

## 3. Interactive CLI (needs a loop device)

```bash
# Create a 10 MB test image and attach it
dd if=/dev/zero of=/tmp/test.img bs=1M count=10
sudo losetup /dev/loop0 /tmp/test.img

cd src
make
sudo zinf shell /dev/loop0
```

Then type commands:

```
> log init           # or: log init --ring
> info
> cfg show
> msg save 42
> raid sensor 10 23.5 60.0
> scrub
> help
```

---

## 4. Benchmark

```bash
sudo zinf bench /dev/loop0
```

Outputs a CSV of throughput and latency across different chunk sizes.

---

## 5. Read-Only Image Inspection & Scrubbing (no sudo)

```bash
zinf info /tmp/test.img
zinf scrub /tmp/test.img
```

`zinf info` opens the volume strictly read-only via `zinf_open_readonly()`, displaying Format version, linear/ring mode, active checkpoint slot & generation, boot session, next sequence number, RAID offset, committed fill %, and message-log usage. `zinf scrub` verifies and repairs all committed mirrors.

---

## 6. YAML codegen

```bash
# Edit zinf.yaml (change mirror_count, add data types, etc.)
nano zinf.yaml

# Regenerate config.h and config.c
python3 tools/zinf_gen.py zinf.yaml src/config/

# Rebuild
cd src && make
```

---

## Cleanup

```bash
sudo losetup -d /dev/loop0
rm /tmp/test.img
```

## 7. User testing

See [User Test Evaluation](user-test-evaluation.md) for the user testing findings and protocol summary.

### Researchers
At least 3 researchers must participate. Each reads measurement data from a ZINF-formatted device and exports it to CSV using ZINF Studio.

### Developers
At least 3 developers must participate. Each integrates ZINF into a predefined reference project from scratch.

---

## 8. Renode Bare-Metal, Zephyr, Power-Loss & Studio Acceptance Suite

```bash
python3 tests/renode/run_acceptance.py
```

Exercises real compiled ARM Cortex-M4 ELF binaries on an emulated `STM32F4` Discovery platform (`tests/renode/stm32f4_zinf.repl`) with a shared SPI1 bus (`PA4` → SD card, `PC4` → companion SPI sensor), paired directly with ZINF Studio's Rust export engine:

1. **Non-destructive open verification:** Opens a pre-populated non-ZINF image (`rc=7`) and a damaged Format v5 image (`rc=8`) in Renode and verifies byte-for-byte identical SHA256 hashes before and after.
2. **Bare-metal → Zephyr RTOS persistent handoff → Studio dual CSV export:**
   - Bare-metal STM32F4 firmware (Session 1) formats the SD card, exchanges frames with the shared-bus SPI sensor (`5AC3/5AC3`), tests queue saturation, flush isolation, and NVIC `EXTI0` IRQ submission, and commits 7 interleaved `env_t`/`imu_t` records with `boot_ms`, `utc_ms`, `boot_us`, `utc_us`, and absent timestamps plus an all-zero reading.
   - Upstream Zephyr RTOS v4.0.0 (`examples/zephyr_app`) boots on the same persistent SD image (Session 2), spawns two concurrent producer threads sharing SPI1 with the companion sensor while a background worker drains I/O, and appends 8 mixed records.
   - Studio exports both **Combined** and **Per-Type** CSV layouts and verifies all 15 rows, fields, global `seq` numbers (`0..14`), timestamps, and boot sessions (`1` vs `2`).
3. **Three-stage Renode power-loss interruption & recovery:** Cuts power inside Renode during (a) mirrored data writes (`DATA_WRITE`), (b) Barrier 1 data sync (`SYNC_DATA`), and (c) torn checkpoint publication (`CKPT_TORN`), reboots, recovers via `zinf_open()`, appends a new batch in Session 2, and verifies exact Studio export with 0 corruption and 0 gaps.

---

## 9. Shared Rust Crate, Headless CLI & ZINF Studio Tests

```bash
# Shared Rust decoder/exporter workspace tests (ring-wrapped v5, CSV, JSONL, Apache Parquet round-trips)
cargo test --manifest-path crates/Cargo.toml --workspace

# Build headless exporter CLI
cargo build --manifest-path crates/Cargo.toml -p zinf-export

# Studio Tauri backend integration tests (counted, legacy v4, mixed types, dual CSV layouts via zinf-core)
cd zinf-studio/src-tauri && cargo test --lib

# Svelte 5 + TailwindCSS v4 + shadcn-svelte type check (0 errors, 0 warnings) & Vite production bundle
cd zinf-studio && bun run check && bun run build
```
