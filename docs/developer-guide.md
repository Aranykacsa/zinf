# Developer guide to storage, durable commits, and CSV export

## Following a batch of measurements

1. **Producer submission:**
   - **Async path (recommended for embedded / RTOS):** Producers (threads, main loop, or ISRs) serialize each struct with `<type>_to_wire()` and call [`zinf_submit()`](../src/core/async/zinf_async.c) with the YAML `type_id`, wire bytes, and optional `zinf_timestamp_t` (`utc_ms`, `boot_ms`, `utc_us`, `boot_us`, or `NULL`). The record is copied into the caller-owned fixed RAM workspace in `O(wire_len)` without blocking on storage I/O.
   - **Synchronous path:** Call [`zinf_write_record()`](../src/core/api/api.c) for one typed record (`0x82`) or [`raid_sensor_values()`](../src/core/api/api.c) for legacy/single-type `sensor_t` arrays (`0x81`).
2. **Sector framing & RAID mirroring:**
   - The [storage core](../src/core/storage/storage.c) packs whole framed records into `0x82` sectors (16-byte sector header with `boot_session`, `first_seq`, `record_count`, and `used_bytes`, followed by framed records; records are never split across sectors).
   - Each sector is stamped with a CRC32 covering bytes `[0 .. 507]` and written across all non-blacklisted mirrors at `physical = logical + m * mirror_offset`.
3. **Two-barrier durable checkpoint commit (Format v5 linear & ring):**
   - In circular/ring mode (`zinf_format_ring()`), if a batch would overwrite previously committed sectors, the writer first publishes and syncs a **Barrier-0 retire checkpoint** advancing `tail_sector` past the target LBAs so live committed sectors are never modified in place.
   - After every logical sector in the batch has at least one written mirror, the writer calls `driver->sync()` (**Barrier 1**), writes the next CRC32-protected checkpoint (`generation + 1`, `last_sector`, `next_seq`, `boot_session`, `ring_wraps`, `tail_sector`) into the alternate physical checkpoint slot (`log_sector + 0` ↔ `log_sector + 1`), and calls `driver->sync()` (**Barrier 2**).
   - Only after Barrier 2 succeeds does the async logger advance RAM state and report `ZINF_BATCH_COMMITTED`.
4. **Shared Rust decoder, headless CLI & Studio export:**
   - [`crates/zinf-core`](../crates/zinf-core/) opens the medium strictly read-only via `zinf_open_readonly()` (supporting linear & ring-wrapped Format v5 and legacy Format v4), loads all `data_types` from `zinf.yaml`, iterates committed sectors in chronological order, decodes `0x82` / `0x81` / `0x01` payloads, and exports **Combined** or **Per-Type** **CSV**, **JSONL**, and Snappy-compressed **Apache Parquet** files. Both the headless [`crates/zinf-export`](../crates/zinf-export/) CLI and [ZINF Studio](../zinf-studio/) delegate directly to `zinf-core`.

## Sector boundary & zero-measurement guarantees

- **`0x82` typed sectors:** Carry explicit `record_count`, `used_bytes`, and per-record `wire_len`. Complete records never split across sectors, and all-zero measurements are always preserved verbatim.
- **`0x81` counted sensor sectors:** Store up to 63 eight-byte `sensor_t` records with the exact count in bytes `[506..507]`; record 64 starts at offset 1 of the next sector, and all-zero readings are preserved.
- **Unreadable sectors:** Studio records skipped logical sector ranges in the partial-export notice and continues exporting subsequent readable sectors.

## Local verification

Run the following commands from the repository root (or inside the Docker verification images):

| Component | Command | What it verifies |
|---|---|---|
| Linux CLI & probe | `make -C src all probe` | Regenerates config if needed and builds `zinf` (`format [--ring]`, `info`, `scrub`, `fill`, `shell`, `export`) and `zinf-probe`. |
| Core + Durable + Async C suite | `make -C tests clean all run` | Exercises CRC, Format v5 checkpoints, linear & ring power-loss matrices, embedded readback cursor, card hot-swap/remount, async queue/flush/full/pthread concurrency, mock SPI SD, and scrub/fault handling. |
| ASan / UBSan C suite | `make -C tests clean && make -C tests CC="gcc -fsanitize=address,undefined -fno-omit-frame-pointer" run` | Memory safety and undefined-behavior checks across all C tests. |
| Shared Rust crate & CLI | `cargo test --manifest-path crates/Cargo.toml --workspace` | Verifies linear & ring-wrapped Format v5 decoding, scrubbing, and CSV/JSONL/Apache Parquet round-trips. |
| Build-system examples | Build `examples/baremetal_make`, `examples/baremetal_cmake`, `examples/linux_block`, `examples/zephyr_app` | Verifies one-line Make, CMake, Linux block, and Zephyr module integration. |
| Renode + Zephyr + Studio E2E | `python3 tests/renode/run_acceptance.py` | Verifies non-destructive open (SHA256 unchanged), bare-metal → Zephyr persistent handoff + shared SPI + Studio Combined & Per-Type CSVs, and 3-stage Renode power-loss interruption recovery. |
| Studio Rust tests | `cd zinf-studio/src-tauri && cargo test --lib` | Verifies counted/legacy/mixed-type/timestamp/boot-session decoding and dual CSV export layouts via `zinf-core`. |
| Studio frontend | `cd zinf-studio && bun run check && bun run build` | Type-checks Svelte 5 + TailwindCSS + shadcn-svelte UI (0 errors, 0 warnings) and builds production frontend bundle. |

See the [Embedded Porting Guide](embedded-porting.md) for firmware integration and the [Testing Overview](testing/test.md) for detailed test suite documentation.
