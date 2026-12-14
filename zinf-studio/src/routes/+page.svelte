<script lang="ts">
  import { invoke } from "@tauri-apps/api/core";
  import { listen } from "@tauri-apps/api/event";
  import { save, open } from "@tauri-apps/plugin-dialog";
  import { readTextFile, writeTextFile } from "@tauri-apps/plugin-fs";
  import { onMount } from "svelte";
  import HeaderBar from "$lib/components/HeaderBar.svelte";
  import HardwareSidebar from "$lib/components/HardwareSidebar.svelte";
  import ExplorerView from "$lib/components/ExplorerView.svelte";
  import ConfiguratorView from "$lib/components/ConfiguratorView.svelte";
  import SdkGeneratorView from "$lib/components/SdkGeneratorView.svelte";
  import type {
    DeviceInfo,
    ExportFormat,
    ExportLayout,
    ExtractionResult,
    ExtractProgress,
    ScrubResult,
    SectorRow,
    VolumeInfo,
    ZinfYamlConfig,
  } from "$lib/types";

  // --- Navigation & Device State ---
  let activeTab = $state<"explorer" | "configurator" | "sdk">("explorer");
  let devices = $state<DeviceInfo[]>([]);
  let selectedDevice = $state<DeviceInfo | null>(null);
  let volumeInfo = $state<VolumeInfo | null>(null);
  let scanning = $state(false);

  // --- Explorer / Export State ---
  let tableRows = $state<SectorRow[]>([]);
  let totalRecords = $state(0);
  let gaps = $state<[number, number][]>([]);
  let extracting = $state(false);
  let extractProgress = $state<ExtractProgress | null>(null);
  let scrubbing = $state(false);
  let scrubResult = $state<ScrubResult | null>(null);

  let previewMode = $state(false);
  let previewFilename = $state("");
  let columnNamesFromCsv = $state<string[]>([]);
  let extractedColumns = $state<string[]>([]);
  let exportFormat = $state<ExportFormat>("csv");
  let exportLayout = $state<ExportLayout>("combined");
  let exportNotice = $state("");
  let extractError = $state("");

  // --- Schema Configurator State ---
  let yamlText = $state("");
  let yamlSaving = $state(false);
  let yamlSaveMsg = $state("");
  let config = $state<ZinfYamlConfig>({
    sector_size: 512,
    mirror_count: 3,
    metadata_sectors: 4,
    header_size: 1,
    max_bad_sectors: 64,
    data_types: [
      {
        name: "sensor_t",
        id: 1,
        fields: [
          { name: "temp", type: "float" },
          { name: "humidity", type: "float" },
        ],
      },
    ],
  });

  // --- SDK Generator State ---
  let sensorName = $state("my_sensor");
  let busType = $state("spi");
  let sdkFiles = $state<Record<string, string>>({});
  let sdkActiveFile = $state("");
  let sdkGenerating = $state(false);

  let columnNames = $derived(
    previewMode
      ? columnNamesFromCsv
      : extractedColumns.length > 0
        ? extractedColumns
        : (config.data_types[0]?.fields.map((f) => f.name) ?? [])
  );

  onMount(async () => {
    await loadYaml();
    await scanDevices();
    await listen<ExtractProgress>("extract-progress", (e) => {
      extractProgress = e.payload;
    });
  });

  async function loadYaml() {
    try {
      yamlText = await invoke<string>("load_yaml");
      await syncYamlToVisual();
    } catch {
      yamlText =
        "zinf:\n  sector_size: 512\n  mirror_count: 3\n  metadata_sectors: 4\n  header_size: 1\n  max_bad_sectors: 64\n  data_types:\n    - name: sensor_t\n      id: 1\n      fields:\n        - { name: temp, type: float }\n        - { name: humidity, type: float }\n";
      await syncYamlToVisual();
    }
  }

  async function syncYamlToVisual() {
    try {
      config = await invoke<ZinfYamlConfig>("get_config", { yamlText });
    } catch (e) {
      console.error("Visual sync error:", e);
    }
  }

  async function syncVisualToYaml() {
    try {
      yamlText = await invoke<string>("serialize_config", {
        config: $state.snapshot(config),
      });
    } catch (e) {
      console.error("YAML sync error:", e);
    }
  }

  async function importYaml() {
    const path = await open({
      multiple: false,
      filters: [{ name: "YAML", extensions: ["yaml", "yml"] }],
    });
    if (typeof path === "string") {
      yamlText = await readTextFile(path);
      await syncYamlToVisual();
    }
  }

  async function exportYaml() {
    const path = await save({
      title: "Export YAML",
      defaultPath: "zinf_exported.yaml",
      filters: [{ name: "YAML", extensions: ["yaml", "yml"] }],
    });
    if (typeof path === "string") {
      await syncVisualToYaml();
      await writeTextFile(path, yamlText);
    }
  }

  async function scanDevices() {
    scanning = true;
    try {
      devices = await invoke<DeviceInfo[]>("scan_devices");
    } catch (e) {
      console.error(e);
    } finally {
      scanning = false;
    }
  }

  async function selectDevice(d: DeviceInfo) {
    selectedDevice = d;
    previewMode = false;
    previewFilename = "";
    exportNotice = "";
    extractError = "";
    tableRows = [];
    totalRecords = 0;
    gaps = [];
    scrubResult = null;
    extractProgress = null;
    volumeInfo = null;
    try {
      volumeInfo = await invoke<VolumeInfo>("inspect_volume", {
        devicePath: d.path,
      });
    } catch (e) {
      extractError = String(e);
    }
  }

  async function openLocalImage() {
    const path = await open({
      multiple: false,
      filters: [{ name: "Disk Images", extensions: ["img", "bin", "raw"] }],
    });
    if (typeof path !== "string") return;
    try {
      const info = await invoke<VolumeInfo>("inspect_volume", {
        devicePath: path,
      });
      const dev: DeviceInfo = {
        path,
        version: info.format_version,
        ring_mode: info.ring_mode,
      };
      if (!devices.some((x) => x.path === path)) {
        devices = [dev, ...devices];
      }
      await selectDevice(dev);
      activeTab = "explorer";
    } catch (e) {
      extractError = String(e);
      activeTab = "explorer";
    }
  }

  async function openLocalCsv() {
    const path = await open({
      multiple: false,
      filters: [{ name: "CSV", extensions: ["csv"] }],
    });
    if (typeof path !== "string") return;
    try {
      const [headers, rows] = await invoke<[string[], SectorRow[]]>("preview_csv", {
        path,
      });
      selectedDevice = null;
      volumeInfo = null;
      previewMode = true;
      previewFilename = path.split("/").pop() ?? "unnamed.csv";
      columnNamesFromCsv = headers;
      exportNotice = "";
      extractError = "";
      gaps = [];
      tableRows = rows;
      totalRecords = rows.length;
      activeTab = "explorer";
    } catch (e) {
      extractError = String(e);
    }
  }

  async function runExtraction(saveToDisk: boolean) {
    if (!selectedDevice) return;
    exportNotice = "";
    extractError = "";
    extracting = true;
    extractProgress = null;
    tableRows = [];
    totalRecords = 0;
    gaps = [];

    let outPath = "";
    if (saveToDisk) {
      const ext = exportFormat;
      const filterName =
        ext === "parquet" ? "Apache Parquet" : ext === "jsonl" ? "JSON Lines" : "CSV";
      const chosen = await save({
        title: `Export ${filterName}`,
        defaultPath: `zinf_data.${ext}`,
        filters: [{ name: filterName, extensions: [ext] }],
      }).catch(() => null);
      if (typeof chosen !== "string" || !chosen) {
        extracting = false;
        return;
      }
      outPath = chosen;
    }

    try {
      const result = await invoke<ExtractionResult>("extract_data", {
        devicePath: selectedDevice.path,
        outputCsv: outPath,
        yamlText,
        layout: exportLayout,
        format: exportFormat,
      });
      extractedColumns = result.columns;
      tableRows = result.rows;
      totalRecords = result.total_records;
      gaps = result.gaps;
      volumeInfo = result.volume;

      const notices: string[] = [];
      if (result.output_files.length > 0) {
        const names = result.output_files.map((p) => p.split("/").pop()).join(", ");
        notices.push(
          `Exported ${result.total_records.toLocaleString()} records (${exportFormat.toUpperCase()} / ${exportLayout}) to ${names}.`
        );
      } else {
        notices.push(
          `Loaded ${result.total_records.toLocaleString()} records live from ${selectedDevice.path.split("/").pop()}.`
        );
      }
      if (result.gaps.length > 0) {
        const ranges = result.gaps.map(([s, e]) => (s === e ? `${s}` : `${s}–${e}`));
        notices.push(`Partial read — skipped unreadable logical sectors: ${ranges.join(", ")}.`);
      }
      if (result.legacy) {
        notices.push(
          "Legacy data detected: batch boundaries and zero-valued records in v4/0x01 sectors cannot be distinguished reliably from padding."
        );
      }
      exportNotice = notices.join(" ");
    } catch (e) {
      extractError = String(e);
      console.error(e);
    } finally {
      extracting = false;
    }
  }

  async function verifyIntegrity() {
    if (!selectedDevice) return;
    scrubbing = true;
    scrubResult = null;
    extractError = "";
    try {
      scrubResult = await invoke<ScrubResult>("verify_integrity", {
        devicePath: selectedDevice.path,
      });
    } catch (e) {
      extractError = String(e);
    } finally {
      scrubbing = false;
    }
  }

  async function saveAndRegenerate() {
    yamlSaving = true;
    yamlSaveMsg = "";
    try {
      yamlSaveMsg = await invoke<string>("generate_config", { yamlText });
      await syncYamlToVisual();
    } catch (e) {
      yamlSaveMsg = String(e);
    } finally {
      yamlSaving = false;
    }
  }

  async function generateSdk() {
    sdkGenerating = true;
    sdkFiles = {};
    try {
      sdkFiles = await invoke<Record<string, string>>("generate_sdk", {
        sensorName,
        busType,
        yamlText,
      });
      sdkActiveFile = Object.keys(sdkFiles)[0] ?? "";
    } catch (e) {
      console.error(e);
    } finally {
      sdkGenerating = false;
    }
  }
</script>

<HeaderBar bind:activeTab />

<div class="flex-1 flex overflow-hidden">
  <HardwareSidebar
    {devices}
    {selectedDevice}
    {scanning}
    onScan={scanDevices}
    onSelect={selectDevice}
    onOpenImage={openLocalImage}
    onOpenCsv={openLocalCsv}
  />

  <main class="flex-1 bg-background p-4 overflow-hidden flex flex-col">
    <div class="flex-1 bg-card/70 rounded-2xl border border-border flex flex-col overflow-hidden shadow-xs">
      {#if activeTab === "explorer"}
        <ExplorerView
          {selectedDevice}
          {volumeInfo}
          {previewMode}
          {previewFilename}
          {tableRows}
          {totalRecords}
          {columnNames}
          {gaps}
          {extracting}
          {extractProgress}
          {scrubbing}
          {scrubResult}
          {exportNotice}
          {extractError}
          bind:exportFormat
          bind:exportLayout
          onOpenCsv={openLocalCsv}
          onOpenImage={openLocalImage}
          onInspectLive={() => runExtraction(false)}
          onExport={() => runExtraction(true)}
          onVerifyIntegrity={verifyIntegrity}
        />
      {:else if activeTab === "configurator"}
        <ConfiguratorView
          bind:config
          bind:yamlText
          {yamlSaving}
          {yamlSaveMsg}
          onSyncVisualToYaml={syncVisualToYaml}
          onSyncYamlToVisual={syncYamlToVisual}
          onImportYaml={importYaml}
          onExportYaml={exportYaml}
          onSaveAndRegenerate={saveAndRegenerate}
        />
      {:else}
        <SdkGeneratorView
          bind:sensorName
          bind:busType
          {sdkFiles}
          bind:sdkActiveFile
          {sdkGenerating}
          onGenerate={generateSdk}
        />
      {/if}
    </div>
  </main>
</div>
