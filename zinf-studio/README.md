# ZINF Studio

Desktop GUI for inspecting, plotting, scrubbing, and exporting ZINF Format v5 (linear and circular ring) and legacy Format v4 storage media, editing `zinf.yaml` schemas, and generating C integration scaffolds.

## Stack & Architecture

- **Backend:** Tauri 2 (Rust) delegating all C11 storage FFI, device discovery, volume inspection, scrubbing, and CSV/JSONL/Apache Parquet exporting to the shared [`crates/zinf-core`](../crates/zinf-core/) crate.
- **Frontend:** Svelte 5 + TailwindCSS v4 + shadcn-svelte primitives (`bits-ui` v2 + `lucide-svelte`) in `src/lib/components/ui/`.
- **Views (`src/lib/components/`):**
  - `HeaderBar.svelte` & `HardwareSidebar.svelte` — device discovery (with Format version & Ring/Linear badges), direct `.img` loading, and offline CSV preview.
  - `ExplorerView.svelte` & `TimeSeriesChart.svelte` — read-only volume summary cards, interactive zoomable multi-series SVG charts (with boot-session boundary markers and unreadable-sector gap bands), filterable/paginated data table, RAID scrub, and Combined / Per-Type export to **CSV**, **JSONL**, and **Apache Parquet**.
  - `ConfiguratorView.svelte` — bidirectional visual & raw YAML schema editor (`zinf.yaml` → `tools/zinf_gen.py`).
  - `SdkGeneratorView.svelte` — guided C driver scaffold generator with clipboard copy.

## Development & Verification

```bash
# Frontend type-check & production bundle
bun install
bun run check
bun run build

# Rust backend unit/integration tests
cd src-tauri && cargo test --lib

# Desktop dev server / release build
bun run tauri dev
bun run tauri build
```

See [docs/studio-usage.md](../docs/studio-usage.md) for the full user guide and headless `zinf-export` CLI documentation.
