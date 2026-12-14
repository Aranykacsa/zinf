<script lang="ts">
  import { Code, Copy, Check } from "lucide-svelte";
  import { Button } from "$lib/components/ui/button";
  import { Badge } from "$lib/components/ui/badge";
  import { Card, CardHeader, CardTitle, CardDescription, CardContent } from "$lib/components/ui/card";
  import { Input } from "$lib/components/ui/input";
  import { Label } from "$lib/components/ui/label";
  import { Tabs, TabsList, TabsTrigger } from "$lib/components/ui/tabs";

  interface Props {
    sensorName: string;
    busType: string;
    sdkFiles: Record<string, string>;
    sdkActiveFile: string;
    sdkGenerating: boolean;
    onGenerate: () => void;
  }

  let {
    sensorName = $bindable(),
    busType = $bindable(),
    sdkFiles,
    sdkActiveFile = $bindable(),
    sdkGenerating,
    onGenerate,
  }: Props = $props();

  let copied = $state(false);
  let fileNames = $derived(Object.keys(sdkFiles));

  async function copyActiveFile() {
    const content = sdkFiles[sdkActiveFile];
    if (!content) return;
    try {
      await navigator.clipboard.writeText(content);
      copied = true;
      setTimeout(() => (copied = false), 1800);
    } catch {
      /* clipboard may be unavailable in headless preview */
    }
  }
</script>

<div class="flex-1 overflow-y-auto p-6">
  <div class="max-w-5xl mx-auto space-y-6">
    <Card class="bg-primary text-primary-foreground border-primary">
      <CardContent class="p-6 flex flex-col sm:flex-row items-start sm:items-center gap-5">
        <div class="p-3.5 rounded-2xl bg-background/15 border border-white/15 shrink-0">
          <Code size={30} />
        </div>
        <div class="space-y-1">
          <h2 class="text-lg font-black uppercase tracking-tight">Guided C Driver SDK Generator</h2>
          <p class="text-xs opacity-85 leading-relaxed max-w-2xl">
            Produce a hardened C integration scaffold with schema-aware wire serialization, bus locking guards, and drop-in Format v5 logger wiring.
          </p>
        </div>
      </CardContent>
    </Card>

    <div class="grid grid-cols-1 lg:grid-cols-3 gap-6">
      <Card class="lg:col-span-1 h-fit">
        <CardHeader>
          <CardTitle>Target Parameters</CardTitle>
          <CardDescription>Configure sensor identifier & peripheral bus</CardDescription>
        </CardHeader>
        <CardContent class="space-y-5">
          <div class="space-y-1.5">
            <Label for="sdk-sensor-name">Sensor / Device ID</Label>
            <Input
              id="sdk-sensor-name"
              bind:value={sensorName}
              placeholder="e.g. bme280"
            />
          </div>

          <div class="space-y-2">
            <Label>Bus Protocol</Label>
            <div class="grid grid-cols-2 gap-2">
              {#each ["spi", "i2c", "uart", "custom"] as bus}
                <Button
                  variant={busType === bus ? "default" : "outline"}
                  size="sm"
                  onclick={() => (busType = bus)}
                >
                  {bus}
                </Button>
              {/each}
            </div>
          </div>

          <Button
            variant="accent"
            size="lg"
            class="w-full"
            onclick={onGenerate}
            disabled={sdkGenerating}
          >
            {sdkGenerating ? "Generating..." : "Generate SDK Package"}
          </Button>
        </CardContent>
      </Card>

      <Card class="lg:col-span-2 flex flex-col min-h-[440px]">
        {#if fileNames.length > 0}
          <CardHeader class="flex-row flex-wrap items-center justify-between gap-2 border-b border-border/60 pb-3">
            <Tabs
              value={sdkActiveFile}
              onValueChange={(v) => (sdkActiveFile = v)}
            >
              <TabsList class="overflow-x-auto max-w-full no-scrollbar">
                {#each fileNames as fname (fname)}
                  <TabsTrigger value={fname} class="normal-case font-mono text-[11px]">
                    {fname}
                  </TabsTrigger>
                {/each}
              </TabsList>
            </Tabs>

            <div class="flex items-center gap-2">
              <Badge variant="accent">Generated</Badge>
              <Button variant="outline" size="sm" onclick={copyActiveFile}>
                {#if copied}
                  <Check size={12} /> Copied
                {:else}
                  <Copy size={12} /> Copy
                {/if}
              </Button>
            </div>
          </CardHeader>
          <CardContent class="flex-1 overflow-auto pt-4">
            <pre class="text-[11px] leading-relaxed text-foreground/85 font-mono whitespace-pre">{sdkFiles[sdkActiveFile] ?? ""}</pre>
          </CardContent>
        {:else}
          <CardContent class="flex-1 flex flex-col items-center justify-center text-muted-foreground/50 gap-3 py-16">
            <Code size={44} strokeWidth={1.25} />
            <p class="text-[11px] font-black uppercase tracking-widest">
              Click Generate SDK Package to inspect C sources
            </p>
          </CardContent>
        {/if}
      </Card>
    </div>
  </div>
</div>
