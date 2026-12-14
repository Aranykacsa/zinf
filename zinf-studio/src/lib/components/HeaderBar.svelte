<script lang="ts">
  import { Cpu, Database, Settings, Code } from "lucide-svelte";
  import { Tabs, TabsList, TabsTrigger } from "$lib/components/ui/tabs";
  import { Badge } from "$lib/components/ui/badge";

  interface Props {
    activeTab: "explorer" | "configurator" | "sdk";
  }

  let { activeTab = $bindable() }: Props = $props();
</script>

<header class="h-14 border-b border-border bg-secondary/80 backdrop-blur-xs flex items-center justify-between px-4 shrink-0 z-20 shadow-xs">
  <div class="flex items-center gap-2.5 min-w-44">
    <div class="p-1.5 bg-primary rounded-lg text-primary-foreground shadow-xs">
      <Cpu size={18} />
    </div>
    <div class="flex flex-col">
      <span class="font-black tracking-tighter text-sm uppercase leading-none">
        ZINF<span class="font-normal opacity-60">Studio</span>
      </span>
      <span class="text-[9px] text-muted-foreground font-bold uppercase tracking-widest mt-0.5">
        Embedded Sector Logger
      </span>
    </div>
  </div>

  <Tabs
    value={activeTab}
    onValueChange={(v) => {
      if (v === "explorer" || v === "configurator" || v === "sdk") {
        activeTab = v;
      }
    }}
  >
    <TabsList>
      <TabsTrigger value="explorer">
        <Database size={13} /> Explorer
      </TabsTrigger>
      <TabsTrigger value="configurator">
        <Settings size={13} /> Configurator
      </TabsTrigger>
      <TabsTrigger value="sdk">
        <Code size={13} /> SDK Gen
      </TabsTrigger>
    </TabsList>
  </Tabs>

  <div class="min-w-44 flex justify-end items-center gap-2">
    <Badge variant="outline">Format v5</Badge>
    <Badge variant="accent">Ring + Parquet</Badge>
  </div>
</header>
