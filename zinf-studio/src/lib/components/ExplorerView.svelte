<script lang="ts">
  import {
    Database,
    Activity,
    Download,
    CheckCircle2,
    AlertCircle,
    FileJson,
    LineChart,
    Table as TableIcon,
    Eye,
    ShieldCheck,
    RotateCw,
    Info,
  } from "lucide-svelte";
  import { Button } from "$lib/components/ui/button";
  import { Badge } from "$lib/components/ui/badge";
  import { Card, CardContent } from "$lib/components/ui/card";
  import { Alert } from "$lib/components/ui/alert";
  import { Progress } from "$lib/components/ui/progress";
  import { Select } from "$lib/components/ui/select";
  import { Tabs, TabsList, TabsTrigger } from "$lib/components/ui/tabs";
  import { Input } from "$lib/components/ui/input";
  import {
    Table,
    TableHeader,
    TableBody,
    TableRow,
    TableHead,
    TableCell,
  } from "$lib/components/ui/table";
  import TimeSeriesChart from "./TimeSeriesChart.svelte";
  import {
    formatRowTimestamp,
    type DeviceInfo,
    type ExportFormat,
    type ExportLayout,
    type ExtractProgress,
    type ScrubResult,
    type SectorRow,
    type VolumeInfo,
  } from "$lib/types";

  interface Props {
    selectedDevice: DeviceInfo | null;
    volumeInfo: VolumeInfo | null;
    previewMode: boolean;
    previewFilename: string;
    tableRows: SectorRow[];
    totalRecords: number;
    columnNames: string[];
    gaps: [number, number][];
    extracting: boolean;
    extractProgress: ExtractProgress | null;
    scrubbing: boolean;
    scrubResult: ScrubResult | null;
    exportNotice: string;
    extractError: string;
    exportFormat: ExportFormat;
    exportLayout: ExportLayout;
    onOpenCsv: () => void;
    onOpenImage: () => void;
    onInspectLive: () => void;
    onExport: () => void;
    onVerifyIntegrity: () => void;
  }

  let {
    selectedDevice,
    volumeInfo,
    previewMode,
    previewFilename,
    tableRows,
    totalRecords,
    columnNames,
    gaps,
    extracting,
    extractProgress,
    scrubbing,
    scrubResult,
    exportNotice,
    extractError,
    exportFormat = $bindable(),
    exportLayout = $bindable(),
    onOpenCsv,
    onOpenImage,
    onInspectLive,
    onExport,
    onVerifyIntegrity,
  }: Props = $props();

  let dataSubTab = $state<"chart" | "table">("chart");
  let typeFilter = $state<string>("all");
  let sessionFilter = $state<string>("all");
  let searchFilter = $state<string>("");
  let pageSize = 100;
  let page = $state(0);

  let recordTypes = $derived(
    Array.from(new Set(tableRows.map((r) => r.record_type).filter(Boolean)))
  );
  let bootSessions = $derived(
    Array.from(
      new Set(
        tableRows
          .map((r) => r.boot_session)
          .filter((s): s is number => s != null)
      )
    ).sort((a, b) => a - b)
  );

  let filteredRows = $derived.by(() => {
    const q = searchFilter.trim().toLowerCase();
    return tableRows.filter((row) => {
      if (typeFilter !== "all" && row.record_type !== typeFilter) return false;
      if (sessionFilter !== "all" && String(row.boot_session ?? "") !== sessionFilter) {
        return false;
      }
      if (!q) return true;
      return (
        String(row.seq).includes(q) ||
        row.record_type.toLowerCase().includes(q) ||
        row.timestamp.toLowerCase().includes(q) ||
        row.values.some((v) => v.toLowerCase().includes(q))
      );
    });
  });

  let totalPages = $derived(Math.max(1, Math.ceil(filteredRows.length / pageSize)));
  let safePage = $derived(Math.min(page, totalPages - 1));
  let pagedRows = $derived(
    filteredRows.slice(safePage * pageSize, (safePage + 1) * pageSize)
  );

  let fillPct = $derived(
    volumeInfo && volumeInfo.usable_sectors > 0
      ? Math.round((volumeInfo.committed_sectors / volumeInfo.usable_sectors) * 1000) / 10
      : 0
  );
</script>

<div class="flex-1 flex flex-col overflow-hidden">
  {#if !selectedDevice && !previewMode}
    <div class="flex-1 flex flex-col items-center justify-center p-10 text-center gap-6">
      <div class="p-6 rounded-2xl border border-dashed border-border bg-card/60 text-muted-foreground/50">
        <Database size={52} strokeWidth={1.25} />
      </div>
      <div class="space-y-2 max-w-md">
        <h2 class="text-sm font-black uppercase tracking-widest text-foreground">
          Select a ZINF Device or Disk Image
        </h2>
        <p class="text-xs text-muted-foreground leading-relaxed">
          Pick a detected block device from the sidebar, open a local <code class="font-mono font-bold">.img</code> file directly, or preview an exported CSV.
        </p>
      </div>
      <div class="flex flex-wrap items-center justify-center gap-3">
        <Button variant="default" onclick={onOpenImage}>
          Open Disk Image (.img)
        </Button>
        <Button variant="outline" onclick={onOpenCsv}>
          Preview Offline CSV
        </Button>
      </div>
    </div>
  {:else}
    <!-- Volume Summary Strip -->
    {#if volumeInfo && !previewMode}
      <div class="border-b border-border/70 bg-secondary/30 px-5 py-3 grid grid-cols-2 lg:grid-cols-5 gap-3 shrink-0">
        <Card class="p-3">
          <div class="text-[9px] font-black uppercase tracking-widest text-muted-foreground">
            Volume & Mode
          </div>
          <div class="mt-1 flex items-center gap-1.5 flex-wrap">
            <Badge variant="default">v{volumeInfo.format_version}</Badge>
            {#if volumeInfo.ring_mode}
              <Badge variant="accent">
                <RotateCw size={10} /> Ring{volumeInfo.ring_wrapped ? ` (${volumeInfo.ring_wraps}×)` : ""}
              </Badge>
            {:else}
              <Badge variant="secondary">Linear</Badge>
            {/if}
          </div>
        </Card>

        <Card class="p-3">
          <div class="text-[9px] font-black uppercase tracking-widest text-muted-foreground">
            Checkpoint
          </div>
          <div class="mt-1 text-xs font-mono font-bold text-foreground">
            Slot {volumeInfo.active_slot === 0 ? "A" : "B"} · gen {volumeInfo.generation}
          </div>
          <div class="text-[10px] text-muted-foreground font-mono">
            Session {volumeInfo.boot_session} · next #{volumeInfo.next_seq}
          </div>
        </Card>

        <Card class="p-3">
          <div class="text-[9px] font-black uppercase tracking-widest text-muted-foreground">
            RAID Geometry
          </div>
          <div class="mt-1 text-xs font-mono font-bold text-foreground">
            {volumeInfo.mirror_count}× mirrors · {volumeInfo.sector_size}B
          </div>
          <div class="text-[10px] text-muted-foreground font-mono">
            meta {volumeInfo.metadata_sectors} · off {volumeInfo.mirror_offset}
          </div>
        </Card>

        <Card class="p-3 col-span-2">
          <div class="flex items-center justify-between text-[9px] font-black uppercase tracking-widest text-muted-foreground mb-1.5">
            <span>Committed Storage</span>
            <span class="font-mono text-foreground">
              {volumeInfo.committed_sectors} / {volumeInfo.usable_sectors} sectors ({fillPct}%)
            </span>
          </div>
          <Progress value={volumeInfo.committed_sectors} max={Math.max(1, volumeInfo.usable_sectors)} />
          <div class="mt-1 flex items-center justify-between text-[10px] text-muted-foreground font-mono">
            <span>LBA {volumeInfo.first_committed_sector} → {volumeInfo.last_sector}</span>
            {#if totalRecords > 0}
              <span>{totalRecords.toLocaleString()} decoded records</span>
            {/if}
          </div>
        </Card>
      </div>
    {/if}

    <!-- Main Scrollable Viewport -->
    <div class="flex-1 overflow-auto p-5 space-y-4">
      {#if exportNotice}
        <Alert variant={gaps.length > 0 ? "warning" : "success"}>
          {#if gaps.length > 0}
            <AlertCircle size={15} class="shrink-0 mt-0.5" />
          {:else}
            <Info size={15} class="shrink-0 mt-0.5" />
          {/if}
          <span role="status" class="font-medium leading-relaxed">{exportNotice}</span>
        </Alert>
      {/if}

      {#if extractError}
        <Alert variant="destructive">
          <AlertCircle size={16} class="shrink-0 mt-0.5" />
          <div class="space-y-0.5">
            <div class="font-black uppercase tracking-wider">Hardware / Volume Error</div>
            <div class="text-[11px] opacity-90">{extractError}</div>
          </div>
        </Alert>
      {/if}

      {#if extracting}
        <div class="flex flex-col items-center justify-center py-20 gap-6">
          <div class="relative">
            <div class="w-16 h-16 rounded-full border-4 border-primary/15 border-t-primary animate-spin"></div>
            <Database class="absolute top-1/2 left-1/2 -translate-x-1/2 -translate-y-1/2 text-primary" size={24} />
          </div>
          <div class="w-80 space-y-2 text-center">
            <div class="text-xs font-black text-primary uppercase tracking-[0.2em]">
              Decoding Committed Sectors
            </div>
            {#if extractProgress}
              <Progress value={extractProgress.current} max={Math.max(1, extractProgress.total)} />
              <div class="text-[10px] text-muted-foreground font-mono font-bold">
                {extractProgress.current} / {extractProgress.total} SECTORS
              </div>
            {/if}
          </div>
        </div>
      {:else if tableRows.length > 0}
        <!-- Sub-view Switcher & Filters -->
        <div class="flex flex-wrap items-center justify-between gap-3">
          <Tabs
            value={dataSubTab}
            onValueChange={(v) => {
              if (v === "chart" || v === "table") dataSubTab = v;
            }}
          >
            <TabsList>
              <TabsTrigger value="chart">
                <LineChart size={13} /> Time-Series Chart
              </TabsTrigger>
              <TabsTrigger value="table">
                <TableIcon size={13} /> Records Table ({filteredRows.length})
              </TabsTrigger>
            </TabsList>
          </Tabs>

          <div class="flex flex-wrap items-center gap-2">
            {#if recordTypes.length > 1}
              <Select
                ariaLabel="Filter by record type"
                value={typeFilter}
                onValueChange={(v) => {
                  typeFilter = v;
                  page = 0;
                }}
                options={[
                  { value: "all", label: "All Types" },
                  ...recordTypes.map((t) => ({ value: t, label: t })),
                ]}
                class="h-8 text-[10px]"
              />
            {/if}
            {#if bootSessions.length > 1}
              <Select
                ariaLabel="Filter by boot session"
                value={sessionFilter}
                onValueChange={(v) => {
                  sessionFilter = v;
                  page = 0;
                }}
                options={[
                  { value: "all", label: "All Sessions" },
                  ...bootSessions.map((s) => ({ value: String(s), label: `Session ${s}` })),
                ]}
                class="h-8 text-[10px]"
              />
            {/if}
            {#if dataSubTab === "table"}
              <Input
                placeholder="Search seq, type, value..."
                bind:value={searchFilter}
                oninput={() => (page = 0)}
                class="h-8 w-48 text-[11px]"
              />
            {/if}
          </div>
        </div>

        {#if dataSubTab === "chart"}
          <TimeSeriesChart rows={filteredRows} columns={columnNames} {gaps} />
        {:else}
          <Table>
            <TableHeader>
              <TableRow>
                <TableHead>Seq</TableHead>
                <TableHead>Session</TableHead>
                <TableHead>Type</TableHead>
                <TableHead>Timestamp</TableHead>
                <TableHead>Sector</TableHead>
                {#each columnNames as col}
                  <TableHead>{col}</TableHead>
                {/each}
              </TableRow>
            </TableHeader>
            <TableBody>
              {#each pagedRows as row, i (row.seq + ":" + row.sector + ":" + row.index + ":" + i)}
                <TableRow class={i % 2 === 0 ? "bg-muted/25" : ""}>
                  <TableCell class="font-black text-muted-foreground">{row.seq}</TableCell>
                  <TableCell>
                    {#if row.boot_session != null}
                      <Badge variant="accent" class="py-0 text-[9px]">S{row.boot_session}</Badge>
                    {/if}
                  </TableCell>
                  <TableCell class="font-bold text-foreground">{row.record_type}</TableCell>
                  <TableCell class="text-muted-foreground">{formatRowTimestamp(row)}</TableCell>
                  <TableCell class="text-muted-foreground/60 italic">
                    {row.sector}:{row.index}
                  </TableCell>
                  {#each row.values as v}
                    <TableCell class="font-bold text-primary">{v}</TableCell>
                  {/each}
                </TableRow>
              {/each}
            </TableBody>
          </Table>

          {#if totalPages > 1}
            <div class="flex items-center justify-between pt-1 text-[11px] text-muted-foreground font-mono">
              <span>
                Showing {safePage * pageSize + 1}–{Math.min((safePage + 1) * pageSize, filteredRows.length)} of {filteredRows.length} rows
                {#if totalRecords > tableRows.length}
                  (previewing first {tableRows.length.toLocaleString()} of {totalRecords.toLocaleString()} total)
                {/if}
              </span>
              <div class="flex items-center gap-2">
                <Button
                  variant="outline"
                  size="sm"
                  disabled={safePage === 0}
                  onclick={() => (page = Math.max(0, safePage - 1))}
                >
                  Prev
                </Button>
                <span>Page {safePage + 1} / {totalPages}</span>
                <Button
                  variant="outline"
                  size="sm"
                  disabled={safePage + 1 >= totalPages}
                  onclick={() => (page = Math.min(totalPages - 1, safePage + 1))}
                >
                  Next
                </Button>
              </div>
            </div>
          {/if}
        {/if}
      {:else if !extractError}
        <Card class="border-dashed bg-card/50">
          <CardContent class="py-16 flex flex-col items-center justify-center text-center gap-4">
            <Database size={44} strokeWidth={1.25} class="text-muted-foreground/40" />
            <div class="space-y-1">
              <p class="text-xs font-black uppercase tracking-widest text-foreground">
                Ready to Inspect {selectedDevice?.path.split("/").pop()}
              </p>
              <p class="text-[11px] text-muted-foreground">
                Click <strong>Inspect Live</strong> to plot and browse records immediately, or <strong>Export</strong> to save CSV, JSONL, or Apache Parquet.
              </p>
            </div>
            <div class="flex items-center gap-2">
              <Button variant="accent" onclick={onInspectLive}>
                <Eye size={14} /> Inspect Live
              </Button>
              <Button variant="default" onclick={onExport}>
                <Download size={14} /> Export {exportFormat.toUpperCase()}
              </Button>
            </div>
          </CardContent>
        </Card>
      {/if}
    </div>

    <!-- Bottom Action & Diagnostics Bar -->
    <footer class="min-h-16 border-t border-border bg-secondary/50 px-5 py-2.5 flex flex-wrap items-center gap-3 shrink-0">
      {#if scrubbing}
        <Badge variant="accent" class="animate-pulse py-1 px-2.5">
          <Activity size={13} /> Scrubbing Mirrors…
        </Badge>
      {:else if previewMode}
        <Badge variant="outline" class="py-1 px-2.5">
          <FileJson size={13} /> Offline CSV: {previewFilename}
        </Badge>
      {:else if scrubResult}
        <div class="flex flex-wrap items-center gap-2">
          <Badge variant="accent">
            <CheckCircle2 size={11} /> {scrubResult.healthy} Healthy
          </Badge>
          <Badge variant="secondary">
            <Activity size={11} /> {scrubResult.repaired} Repaired
          </Badge>
          {#if scrubResult.unrecoverable > 0 || scrubResult.repair_failed > 0}
            <Badge variant="destructive">
              <AlertCircle size={11} /> {scrubResult.unrecoverable} Unrecoverable · {scrubResult.repair_failed} Failed
            </Badge>
          {/if}
        </div>
      {/if}

      <div class="ml-auto flex flex-wrap items-center gap-2">
        <Select
          ariaLabel="Export format"
          value={exportFormat}
          disabled={extracting || previewMode}
          onValueChange={(v) => {
            if (v === "csv" || v === "jsonl" || v === "parquet") exportFormat = v;
          }}
          options={[
            { value: "csv", label: "Format: CSV" },
            { value: "jsonl", label: "Format: JSONL" },
            { value: "parquet", label: "Format: Parquet" },
          ]}
          class="w-36"
        />

        <Select
          ariaLabel="Export layout"
          value={exportLayout}
          disabled={extracting || previewMode}
          onValueChange={(v) => {
            if (v === "combined" || v === "per_type") exportLayout = v;
          }}
          options={[
            { value: "combined", label: "Layout: Combined" },
            { value: "per_type", label: "Layout: Per-Type" },
          ]}
          class="w-40"
        />

        <Button
          variant="outline"
          size="sm"
          onclick={onVerifyIntegrity}
          disabled={scrubbing || extracting || previewMode}
        >
          <ShieldCheck size={14} /> Scrub
        </Button>

        <Button
          variant="secondary"
          size="sm"
          onclick={onInspectLive}
          disabled={extracting || previewMode}
        >
          <Eye size={14} /> Inspect
        </Button>

        <Button
          variant="default"
          size="sm"
          onclick={onExport}
          disabled={extracting || previewMode}
        >
          <Download size={14} /> Export {exportFormat.toUpperCase()}
        </Button>
      </div>
    </footer>
  {/if}
</div>
