<script lang="ts">
  import { ZoomIn, ZoomOut, RotateCcw, AlertTriangle, Activity } from "lucide-svelte";
  import { Card, CardHeader, CardTitle, CardContent } from "$lib/components/ui/card";
  import { Button } from "$lib/components/ui/button";
  import { Badge } from "$lib/components/ui/badge";
  import { Select } from "$lib/components/ui/select";
  import { cn } from "$lib/utils";
  import { formatRowTimestamp, type SectorRow } from "$lib/types";

  interface Props {
    rows: SectorRow[];
    columns: string[];
    gaps: [number, number][];
  }

  let { rows, columns, gaps }: Props = $props();

  const PALETTE = [
    "#134e4a", // deep teal
    "#b45309", // amber
    "#2563eb", // cobalt
    "#dc2626", // crimson
    "#7c3aed", // violet
    "#059669", // emerald
    "#db2777", // rose
    "#4f46e5", // indigo
  ];

  interface SeriesPoint {
    rowIndex: number;
    seq: number;
    sector: number;
    xVal: number;
    yVal: number;
    row: SectorRow;
  }

  interface SeriesDef {
    colIndex: number;
    name: string;
    color: string;
    points: SeriesPoint[];
  }

  let xAxisMode = $state<"seq" | "time">("seq");
  let hiddenCols = $state<Record<number, boolean>>({});
  let zoomRange = $state<[number, number] | null>(null);
  let dragStartX = $state<number | null>(null);
  let dragCurrentX = $state<number | null>(null);
  let hoverRowIndex = $state<number | null>(null);
  let svgEl = $state<SVGSVGElement | null>(null);

  const W = 920;
  const H = 340;
  const PAD_L = 62;
  const PAD_R = 24;
  const PAD_T = 26;
  const PAD_B = 40;
  const PLOT_W = W - PAD_L - PAD_R;
  const PLOT_H = H - PAD_T - PAD_B;

  function parseXValue(row: SectorRow, idx: number, mode: "seq" | "time"): number {
    if (mode === "seq") return row.seq;
    if (row.timestamp) {
      if (row.time_base === "utc_ms" || row.time_base === "utc_us") {
        const ms = Date.parse(row.timestamp);
        if (!Number.isNaN(ms)) return ms;
      }
      const num = Number(row.timestamp);
      if (!Number.isNaN(num)) return num;
    }
    return idx;
  }

  let hasTimestamps = $derived(rows.some((r) => Boolean(r.timestamp)));

  // Build numeric series from columns
  let allSeries = $derived.by<SeriesDef[]>(() => {
    const out: SeriesDef[] = [];
    columns.forEach((col, colIndex) => {
      const pts: SeriesPoint[] = [];
      for (let i = 0; i < rows.length; i++) {
        const raw = rows[i].values[colIndex];
        if (raw === undefined || raw === "") continue;
        const y = Number(raw);
        if (Number.isNaN(y) || !Number.isFinite(y)) continue;
        pts.push({
          rowIndex: i,
          seq: rows[i].seq,
          sector: rows[i].sector,
          xVal: parseXValue(rows[i], i, xAxisMode),
          yVal: y,
          row: rows[i],
        });
      }
      if (pts.length > 0) {
        out.push({
          colIndex,
          name: col,
          color: PALETTE[colIndex % PALETTE.length],
          points: pts,
        });
      }
    });
    return out;
  });

  let visibleSeries = $derived(allSeries.filter((s) => !hiddenCols[s.colIndex]));

  let fullXBounds = $derived.by<[number, number]>(() => {
    let min = Infinity;
    let max = -Infinity;
    for (const s of visibleSeries) {
      for (const p of s.points) {
        if (p.xVal < min) min = p.xVal;
        if (p.xVal > max) max = p.xVal;
      }
    }
    if (!Number.isFinite(min) || !Number.isFinite(max)) return [0, 1];
    if (min === max) return [min - 1, max + 1];
    return [min, max];
  });

  let activeXBounds = $derived<[number, number]>(zoomRange ?? fullXBounds);

  let yBounds = $derived.by<[number, number]>(() => {
    const [xMin, xMax] = activeXBounds;
    let min = Infinity;
    let max = -Infinity;
    for (const s of visibleSeries) {
      for (const p of s.points) {
        if (p.xVal < xMin || p.xVal > xMax) continue;
        if (p.yVal < min) min = p.yVal;
        if (p.yVal > max) max = p.yVal;
      }
    }
    if (!Number.isFinite(min) || !Number.isFinite(max)) return [0, 1];
    if (min === max) return [min - 1, max + 1];
    const pad = (max - min) * 0.08;
    return [min - pad, max + pad];
  });

  function mapX(v: number): number {
    const [min, max] = activeXBounds;
    return PAD_L + ((v - min) / (max - min)) * PLOT_W;
  }

  function mapY(v: number): number {
    const [min, max] = yBounds;
    return PAD_T + PLOT_H - ((v - min) / (max - min)) * PLOT_H;
  }

  function unmapX(px: number): number {
    const [min, max] = activeXBounds;
    const t = Math.min(1, Math.max(0, (px - PAD_L) / PLOT_W));
    return min + t * (max - min);
  }

  // Boot session boundary markers (places where boot_session changes)
  let sessionMarkers = $derived.by(() => {
    const markers: { session: number; xVal: number; xPx: number }[] = [];
    let lastSession: number | null = null;
    const [xMin, xMax] = activeXBounds;
    for (let i = 0; i < rows.length; i++) {
      const s = rows[i].boot_session;
      if (s != null && s !== lastSession) {
        const xv = parseXValue(rows[i], i, xAxisMode);
        if (xv >= xMin && xv <= xMax) {
          markers.push({ session: s, xVal: xv, xPx: mapX(xv) });
        }
        lastSession = s;
      }
    }
    return markers;
  });

  // Unreadable sector gap markers mapped onto the plot timeline
  let gapBands = $derived.by(() => {
    const bands: { start: number; end: number; x1: number; x2: number; label: string }[] = [];
    if (gaps.length === 0 || rows.length === 0) return bands;
    const [xMin, xMax] = activeXBounds;

    for (const [gStart, gEnd] of gaps) {
      // Find rows immediately before and after this unreadable sector range
      let beforeIdx = -1;
      let afterIdx = -1;
      for (let i = 0; i < rows.length; i++) {
        if (rows[i].sector < gStart) beforeIdx = i;
        if (rows[i].sector > gEnd && afterIdx === -1) {
          afterIdx = i;
          break;
        }
      }
      const xLeft =
        beforeIdx >= 0 ? parseXValue(rows[beforeIdx], beforeIdx, xAxisMode) : xMin;
      const xRight =
        afterIdx >= 0 ? parseXValue(rows[afterIdx], afterIdx, xAxisMode) : xMax;
      if (xRight < xMin || xLeft > xMax) continue;
      const px1 = mapX(Math.max(xLeft, xMin));
      const px2 = Math.max(px1 + 6, mapX(Math.min(xRight, xMax)));
      const label = gStart === gEnd ? `Gap S${gStart}` : `Gap S${gStart}–${gEnd}`;
      bands.push({ start: gStart, end: gEnd, x1: px1, x2: px2, label });
    }
    return bands;
  });

  function buildPath(pts: SeriesPoint[]): string {
    const [xMin, xMax] = activeXBounds;
    const visible = pts.filter((p) => p.xVal >= xMin && p.xVal <= xMax);
    if (visible.length === 0) return "";
    // Stride downsample only when >1200 points for crisp 60fps SVG paths
    const stride = visible.length > 1200 ? Math.ceil(visible.length / 1200) : 1;
    let d = "";
    let prevSector = visible[0].sector;
    for (let i = 0; i < visible.length; i += stride) {
      const p = visible[i];
      const cmd =
        i === 0 || (gaps.length > 0 && p.sector > prevSector + 1) ? "M" : "L";
      d += `${cmd}${mapX(p.xVal).toFixed(1)},${mapY(p.yVal).toFixed(1)}`;
      prevSector = p.sector;
    }
    return d;
  }

  let yTicks = $derived.by(() => {
    const [min, max] = yBounds;
    const count = 5;
    return Array.from({ length: count }, (_, i) => {
      const val = min + ((max - min) * i) / (count - 1);
      return { val, y: mapY(val) };
    });
  });

  let xTicks = $derived.by(() => {
    const [min, max] = activeXBounds;
    const count = 6;
    return Array.from({ length: count }, (_, i) => {
      const val = min + ((max - min) * i) / (count - 1);
      let label: string;
      if (xAxisMode === "seq") {
        label = `#${Math.round(val)}`;
      } else if (val > 1_000_000_000_000) {
        const d = new Date(val);
        label = Number.isNaN(d.getTime())
          ? Math.round(val).toString()
          : d.toISOString().slice(11, 19) + "Z";
      } else {
        label = Math.round(val).toString();
      }
      return { val, x: mapX(val), label };
    });
  });

  let hoveredRow = $derived(hoverRowIndex != null ? rows[hoverRowIndex] ?? null : null);
  let hoveredX = $derived(
    hoverRowIndex != null && hoveredRow
      ? mapX(parseXValue(hoveredRow, hoverRowIndex, xAxisMode))
      : null
  );

  function toggleSeries(colIdx: number) {
    hiddenCols = { ...hiddenCols, [colIdx]: !hiddenCols[colIdx] };
  }

  function zoom(factor: number) {
    const [min, max] = activeXBounds;
    const mid = (min + max) / 2;
    const half = ((max - min) / 2) * factor;
    const [fMin, fMax] = fullXBounds;
    const nextMin = Math.max(fMin, mid - half);
    const nextMax = Math.min(fMax, mid + half);
    if (nextMax - nextMin <= 0) return;
    zoomRange = [nextMin, nextMax];
  }

  function resetZoom() {
    zoomRange = null;
  }

  function clientToSvgX(e: MouseEvent): number {
    if (!svgEl) return PAD_L;
    const rect = svgEl.getBoundingClientRect();
    return ((e.clientX - rect.left) / rect.width) * W;
  }

  function handleMouseMove(e: MouseEvent) {
    const px = clientToSvgX(e);
    if (dragStartX != null) {
      dragCurrentX = Math.min(W - PAD_R, Math.max(PAD_L, px));
    }
    if (px < PAD_L || px > W - PAD_R || rows.length === 0) {
      hoverRowIndex = null;
      return;
    }
    const targetX = unmapX(px);
    let bestIdx = 0;
    let bestDist = Infinity;
    for (let i = 0; i < rows.length; i++) {
      const xv = parseXValue(rows[i], i, xAxisMode);
      const dist = Math.abs(xv - targetX);
      if (dist < bestDist) {
        bestDist = dist;
        bestIdx = i;
      }
    }
    hoverRowIndex = bestIdx;
  }

  function handleMouseDown(e: MouseEvent) {
    const px = clientToSvgX(e);
    if (px >= PAD_L && px <= W - PAD_R) {
      dragStartX = px;
      dragCurrentX = px;
    }
  }

  function handleMouseUp() {
    if (dragStartX != null && dragCurrentX != null && Math.abs(dragCurrentX - dragStartX) > 10) {
      const a = unmapX(Math.min(dragStartX, dragCurrentX));
      const b = unmapX(Math.max(dragStartX, dragCurrentX));
      if (b > a) zoomRange = [a, b];
    }
    dragStartX = null;
    dragCurrentX = null;
  }

  function handleMouseLeave() {
    hoverRowIndex = null;
    dragStartX = null;
    dragCurrentX = null;
  }
</script>

<Card class="flex flex-col">
  <CardHeader class="flex-row flex-wrap items-center justify-between gap-3 border-b border-border/60 pb-3">
    <div class="flex items-center gap-2.5">
      <Activity size={15} class="text-accent" />
      <CardTitle>Interactive Time-Series Plot</CardTitle>
      {#if sessionMarkers.length > 0}
        <Badge variant="secondary">{sessionMarkers.length} Boot Session{sessionMarkers.length > 1 ? "s" : ""}</Badge>
      {/if}
      {#if gaps.length > 0}
        <Badge variant="destructive">
          <AlertTriangle size={10} /> {gaps.length} Sector Gap{gaps.length > 1 ? "s" : ""}
        </Badge>
      {/if}
    </div>

    <div class="flex items-center gap-2">
      <Select
        ariaLabel="Chart X-axis mode"
        value={xAxisMode}
        onValueChange={(v) => {
          xAxisMode = v === "time" ? "time" : "seq";
          zoomRange = null;
        }}
        options={[
          { value: "seq", label: "X-Axis: Seq #" },
          { value: "time", label: hasTimestamps ? "X-Axis: Timestamp" : "X-Axis: Index" },
        ]}
        class="h-8 text-[10px]"
      />
      <Button variant="outline" size="icon" onclick={() => zoom(0.6)} title="Zoom in">
        <ZoomIn size={13} />
      </Button>
      <Button variant="outline" size="icon" onclick={() => zoom(1.6)} title="Zoom out">
        <ZoomOut size={13} />
      </Button>
      <Button variant="outline" size="icon" onclick={resetZoom} disabled={!zoomRange} title="Reset zoom">
        <RotateCcw size={13} />
      </Button>
    </div>
  </CardHeader>

  <CardContent class="pt-4 space-y-3">
    <!-- Interactive Series Legend -->
    <div class="flex flex-wrap items-center gap-1.5">
      {#each allSeries as s (s.colIndex)}
        {@const hidden = Boolean(hiddenCols[s.colIndex])}
        <button
          type="button"
          onclick={() => toggleSeries(s.colIndex)}
          class={cn(
            "inline-flex items-center gap-1.5 rounded-md border px-2.5 py-1 text-[10px] font-bold uppercase tracking-wider transition-all cursor-pointer",
            hidden
              ? "border-border bg-muted/50 text-muted-foreground opacity-50 line-through"
              : "border-border bg-card text-foreground shadow-2xs hover:bg-muted/60"
          )}
        >
          <span class="h-2.5 w-2.5 rounded-full shrink-0" style="background:{s.color}"></span>
          {s.name}
          <span class="opacity-50 font-mono">({s.points.length})</span>
        </button>
      {/each}
      <span class="ml-auto text-[10px] text-muted-foreground hidden sm:inline">
        Drag across plot to zoom
      </span>
    </div>

    {#if allSeries.length === 0}
      <div class="h-60 flex items-center justify-center rounded-xl border border-dashed border-border text-xs text-muted-foreground">
        No numeric fields available to plot.
      </div>
    {:else}
      <!-- svelte-ignore a11y_no_noninteractive_element_interactions -->
      <div
        class="relative rounded-xl border border-border bg-background/60 p-2 select-none"
        role="application"
        aria-label="ZINF measurement time-series chart"
        onmousemove={handleMouseMove}
        onmousedown={handleMouseDown}
        onmouseup={handleMouseUp}
        onmouseleave={handleMouseLeave}
      >
        <svg
          bind:this={svgEl}
          viewBox="0 0 {W} {H}"
          class="w-full h-auto block cursor-crosshair"
        >
          <!-- Horizontal grid + Y ticks -->
          {#each yTicks as t}
            <line
              x1={PAD_L}
              y1={t.y}
              x2={W - PAD_R}
              y2={t.y}
              stroke="#e7e5e4"
              stroke-width="1"
            />
            <text
              x={PAD_L - 8}
              y={t.y + 3}
              text-anchor="end"
              class="fill-muted-foreground text-[9px] font-mono"
            >
              {Math.abs(t.val) >= 1000 ? t.val.toFixed(0) : t.val.toFixed(2)}
            </text>
          {/each}

          <!-- Vertical X ticks -->
          {#each xTicks as t}
            <line
              x1={t.x}
              y1={PAD_T}
              x2={t.x}
              y2={H - PAD_B}
              stroke="#f5f5f4"
              stroke-width="1"
            />
            <text
              x={t.x}
              y={H - PAD_B + 16}
              text-anchor="middle"
              class="fill-muted-foreground text-[9px] font-mono"
            >
              {t.label}
            </text>
          {/each}

          <!-- Unreadable-sector gap shaded bands -->
          {#each gapBands as band}
            <rect
              x={band.x1}
              y={PAD_T}
              width={band.x2 - band.x1}
              height={PLOT_H}
              fill="#dc2626"
              fill-opacity="0.14"
              stroke="#dc2626"
              stroke-dasharray="3 2"
              stroke-width="1"
            />
            <text
              x={(band.x1 + band.x2) / 2}
              y={PAD_T + 12}
              text-anchor="middle"
              class="fill-destructive text-[8px] font-black uppercase"
            >
              {band.label}
            </text>
          {/each}

          <!-- Boot-session boundary markers -->
          {#each sessionMarkers as m}
            <line
              x1={m.xPx}
              y1={PAD_T}
              x2={m.xPx}
              y2={H - PAD_B}
              stroke="#134e4a"
              stroke-dasharray="4 3"
              stroke-width="1.25"
              opacity="0.7"
            />
            <rect
              x={m.xPx + 3}
              y={PAD_T + 2}
              width="34"
              height="14"
              rx="3"
              fill="#134e4a"
              fill-opacity="0.12"
            />
            <text
              x={m.xPx + 20}
              y={PAD_T + 12}
              text-anchor="middle"
              class="fill-accent text-[8px] font-black"
            >
              S{m.session}
            </text>
          {/each}

          <!-- Data series polylines + sparse point markers -->
          {#each visibleSeries as s (s.colIndex)}
            <path
              d={buildPath(s.points)}
              fill="none"
              stroke={s.color}
              stroke-width="1.8"
              stroke-linejoin="round"
              stroke-linecap="round"
            />
            {#if s.points.length <= 120}
              {#each s.points as p}
                {#if p.xVal >= activeXBounds[0] && p.xVal <= activeXBounds[1]}
                  <circle
                    cx={mapX(p.xVal)}
                    cy={mapY(p.yVal)}
                    r="2.6"
                    fill={s.color}
                    stroke="#ffffff"
                    stroke-width="0.9"
                  />
                {/if}
              {/each}
            {/if}
          {/each}

          <!-- Drag selection highlight -->
          {#if dragStartX != null && dragCurrentX != null}
            <rect
              x={Math.min(dragStartX, dragCurrentX)}
              y={PAD_T}
              width={Math.abs(dragCurrentX - dragStartX)}
              height={PLOT_H}
              fill="#44403c"
              fill-opacity="0.12"
              stroke="#44403c"
              stroke-width="1"
            />
          {/if}

          <!-- Hover crosshair -->
          {#if hoveredX != null && hoveredX >= PAD_L && hoveredX <= W - PAD_R}
            <line
              x1={hoveredX}
              y1={PAD_T}
              x2={hoveredX}
              y2={H - PAD_B}
              stroke="#1c1917"
              stroke-width="1"
              stroke-dasharray="2 2"
            />
          {/if}

          <!-- Axes frame -->
          <rect
            x={PAD_L}
            y={PAD_T}
            width={PLOT_W}
            height={PLOT_H}
            fill="none"
            stroke="#d6d3d1"
            stroke-width="1"
          />
        </svg>

        <!-- Hover readout strip -->
        <div class="mt-2 flex flex-wrap items-center justify-between gap-2 rounded-lg border border-border/60 bg-card px-3 py-1.5 text-[10px] font-mono min-h-8">
          {#if hoveredRow}
            <div class="flex flex-wrap items-center gap-3">
              <span class="font-black text-foreground">#{hoveredRow.seq}</span>
              {#if hoveredRow.boot_session != null}
                <Badge variant="accent" class="py-0 text-[9px]">S{hoveredRow.boot_session}</Badge>
              {/if}
              {#if hoveredRow.record_type}
                <Badge variant="secondary" class="py-0 text-[9px]">{hoveredRow.record_type}</Badge>
              {/if}
              <span class="text-muted-foreground">LBA {hoveredRow.sector}:{hoveredRow.index}</span>
              {#if hoveredRow.timestamp}
                <span class="text-muted-foreground">{formatRowTimestamp(hoveredRow)}</span>
              {/if}
            </div>
            <div class="flex flex-wrap items-center gap-3">
              {#each visibleSeries as s (s.colIndex)}
                {#if hoveredRow.values[s.colIndex]}
                  <span class="inline-flex items-center gap-1 font-bold">
                    <span class="h-2 w-2 rounded-full" style="background:{s.color}"></span>
                    <span class="text-muted-foreground">{s.name}:</span>
                    <span class="text-foreground">{hoveredRow.values[s.colIndex]}</span>
                  </span>
                {/if}
              {/each}
            </div>
          {:else}
            <span class="text-muted-foreground">
              Hover over any data point to inspect exact values, boot sessions, and timestamps.
            </span>
          {/if}
        </div>
      </div>
    {/if}
  </CardContent>
</Card>
