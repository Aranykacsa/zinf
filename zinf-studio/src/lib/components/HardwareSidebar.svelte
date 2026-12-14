<script lang="ts">
  import {
    HardDrive,
    RefreshCw,
    Search,
    ChevronRight,
    FolderOpen,
    FileSpreadsheet,
  } from "lucide-svelte";
  import { Button } from "$lib/components/ui/button";
  import { Badge } from "$lib/components/ui/badge";
  import { Separator } from "$lib/components/ui/separator";
  import { cn } from "$lib/utils";
  import type { DeviceInfo } from "$lib/types";

  interface Props {
    devices: DeviceInfo[];
    selectedDevice: DeviceInfo | null;
    scanning: boolean;
    onScan: () => void;
    onSelect: (d: DeviceInfo) => void;
    onOpenImage: () => void;
    onOpenCsv: () => void;
  }

  let {
    devices,
    selectedDevice,
    scanning,
    onScan,
    onSelect,
    onOpenImage,
    onOpenCsv,
  }: Props = $props();
</script>

<aside class="w-68 bg-secondary/40 border-r border-border flex flex-col shrink-0">
  <div class="p-3.5 flex items-center justify-between border-b border-border/60">
    <h3 class="text-[10px] font-black text-muted-foreground uppercase tracking-widest flex items-center gap-2">
      <HardDrive size={13} /> Hardware & Media
    </h3>
    <Button
      variant="ghost"
      size="icon"
      onclick={onScan}
      disabled={scanning}
      title="Rescan block devices"
    >
      <RefreshCw size={14} class={scanning ? "animate-spin" : ""} />
    </Button>
  </div>

  <div class="flex-1 overflow-y-auto p-2 space-y-1.5">
    {#each devices as d (d.path)}
      <button
        type="button"
        onclick={() => onSelect(d)}
        class={cn(
          "w-full text-left px-3 py-2.5 rounded-xl transition-all group relative border cursor-pointer",
          selectedDevice?.path === d.path
            ? "bg-card border-primary/40 shadow-xs text-foreground"
            : "bg-transparent border-transparent text-muted-foreground hover:bg-muted/70 hover:text-foreground"
        )}
      >
        <div class="flex items-center justify-between gap-2 mb-1 pr-4">
          <span class="text-xs font-bold truncate tracking-tight">
            {d.path.split("/").pop()}
          </span>
          <div class="flex items-center gap-1 shrink-0">
            {#if d.ring_mode}
              <Badge variant="accent" class="px-1.5 py-0 text-[9px]">Ring</Badge>
            {/if}
            <Badge variant="secondary" class="px-1.5 py-0 text-[9px]">v{d.version}</Badge>
          </div>
        </div>
        <div class="text-[10px] opacity-60 font-mono truncate">{d.path}</div>
        {#if selectedDevice?.path === d.path}
          <div class="absolute right-2.5 top-1/2 -translate-y-1/2 text-primary">
            <ChevronRight size={15} />
          </div>
        {/if}
      </button>
    {/each}

    {#if devices.length === 0 && !scanning}
      <div class="flex flex-col items-center justify-center py-10 px-4 text-center text-muted-foreground/60 space-y-2.5">
        <Search size={28} strokeWidth={1.5} />
        <p class="text-[10px] uppercase font-black tracking-widest leading-relaxed">
          No ZINF Block Devices<br />Detected
        </p>
      </div>
    {/if}
  </div>

  <Separator />

  <div class="p-3 space-y-2 bg-secondary/30">
    <Button
      variant="outline"
      size="sm"
      class="w-full justify-start"
      onclick={onOpenImage}
    >
      <FolderOpen size={13} /> Open Disk Image (.img)
    </Button>
    <Button
      variant="ghost"
      size="sm"
      class="w-full justify-start"
      onclick={onOpenCsv}
    >
      <FileSpreadsheet size={13} /> Preview Offline CSV
    </Button>
  </div>
</aside>
