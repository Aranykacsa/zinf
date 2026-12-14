<script lang="ts">
  import {
    Plus,
    Trash2,
    FileUp,
    FileDown,
    CheckCircle2,
    AlertCircle,
    Database,
    FileCode2,
  } from "lucide-svelte";
  import { Button } from "$lib/components/ui/button";
  import { Badge } from "$lib/components/ui/badge";
  import { Card, CardHeader, CardTitle, CardDescription, CardContent } from "$lib/components/ui/card";
  import { Input } from "$lib/components/ui/input";
  import { Textarea } from "$lib/components/ui/textarea";
  import { Label } from "$lib/components/ui/label";
  import { Slider } from "$lib/components/ui/slider";
  import { Select } from "$lib/components/ui/select";
  import { Alert } from "$lib/components/ui/alert";
  import { Tabs, TabsList, TabsTrigger } from "$lib/components/ui/tabs";
  import type { ZinfYamlConfig } from "$lib/types";

  interface Props {
    config: ZinfYamlConfig;
    yamlText: string;
    yamlSaving: boolean;
    yamlSaveMsg: string;
    onSyncVisualToYaml: () => void;
    onSyncYamlToVisual: () => void;
    onImportYaml: () => void;
    onExportYaml: () => void;
    onSaveAndRegenerate: () => void;
  }

  let {
    config = $bindable(),
    yamlText = $bindable(),
    yamlSaving,
    yamlSaveMsg,
    onSyncVisualToYaml,
    onSyncYamlToVisual,
    onImportYaml,
    onExportYaml,
    onSaveAndRegenerate,
  }: Props = $props();

  let settingsTab = $state<"visual" | "yaml">("visual");

  const FIELD_TYPES = [
    { value: "float", label: "float (f32)" },
    { value: "double", label: "double (f64)" },
    { value: "int8_t", label: "int8_t" },
    { value: "uint8_t", label: "uint8_t" },
    { value: "int16_t", label: "int16_t" },
    { value: "uint16_t", label: "uint16_t" },
    { value: "int32_t", label: "int32_t" },
    { value: "uint32_t", label: "uint32_t" },
    { value: "int64_t", label: "int64_t" },
    { value: "uint64_t", label: "uint64_t" },
  ];

  function addDataType() {
    const nextId =
      config.data_types.reduce((max, dt, idx) => Math.max(max, dt.id ?? idx + 1), 0) + 1;
    config.data_types = [
      ...config.data_types,
      { name: `record_${nextId}_t`, id: nextId, fields: [{ name: "value", type: "float" }] },
    ];
    onSyncVisualToYaml();
  }

  function removeDataType(index: number) {
    config.data_types = config.data_types.filter((_, i) => i !== index);
    onSyncVisualToYaml();
  }

  function addField(dtIndex: number) {
    config.data_types[dtIndex].fields = [
      ...config.data_types[dtIndex].fields,
      { name: "new_field", type: "float" },
    ];
    onSyncVisualToYaml();
  }

  function removeField(dtIndex: number, fIndex: number) {
    config.data_types[dtIndex].fields = config.data_types[dtIndex].fields.filter(
      (_, i) => i !== fIndex
    );
    onSyncVisualToYaml();
  }
</script>

<div class="flex-1 flex flex-col overflow-hidden">
  <div class="flex items-center justify-between border-b border-border/60 bg-secondary/40 px-4 py-2 shrink-0">
    <Tabs
      value={settingsTab}
      onValueChange={(v) => {
        if (v === "visual" || v === "yaml") settingsTab = v;
      }}
    >
      <TabsList>
        <TabsTrigger value="visual">Visual Schema</TabsTrigger>
        <TabsTrigger value="yaml">Raw YAML (v5)</TabsTrigger>
      </TabsList>
    </Tabs>

    <div class="flex items-center gap-2">
      <Button variant="outline" size="sm" onclick={onImportYaml}>
        <FileUp size={13} /> Import YAML
      </Button>
      <Button variant="outline" size="sm" onclick={onExportYaml}>
        <FileDown size={13} /> Export YAML
      </Button>
    </div>
  </div>

  <div class="flex-1 overflow-y-auto p-6">
    {#if settingsTab === "visual"}
      <div class="max-w-5xl mx-auto grid grid-cols-1 lg:grid-cols-2 gap-6">
        <!-- Global Geometry Card -->
        <Card>
          <CardHeader>
            <CardTitle>Storage Geometry & Redundancy</CardTitle>
            <CardDescription>
              Compile-time constants generated into <code>src/config/config.h</code>
            </CardDescription>
          </CardHeader>
          <CardContent class="space-y-6">
            <div class="space-y-2">
              <div class="flex items-center justify-between">
                <Label>Mirror Redundancy</Label>
                <Badge variant="default">{config.mirror_count} Copies</Badge>
              </div>
              <Slider
                bind:value={config.mirror_count}
                min={1}
                max={5}
                step={2}
                onValueChange={onSyncVisualToYaml}
              />
              <div class="flex justify-between text-[9px] font-bold uppercase text-muted-foreground">
                <span>1× (No Mirror)</span>
                <span>3× (Majority Vote)</span>
                <span>5× (High Fault)</span>
              </div>
            </div>

            <div class="space-y-2">
              <div class="flex items-center justify-between">
                <Label>Sector Size (Bytes)</Label>
                <Badge variant="secondary">{config.sector_size} B</Badge>
              </div>
              <div class="grid grid-cols-3 gap-2">
                {#each [512, 1024, 4096] as size}
                  <Button
                    variant={config.sector_size === size ? "default" : "outline"}
                    size="sm"
                    onclick={() => {
                      config.sector_size = size;
                      onSyncVisualToYaml();
                    }}
                  >
                    {size} B
                  </Button>
                {/each}
              </div>
            </div>

            <div class="grid grid-cols-2 gap-4">
              <div class="space-y-1.5">
                <Label for="meta-sectors">Metadata Sectors</Label>
                <Input
                  id="meta-sectors"
                  type="number"
                  min={2}
                  max={16}
                  bind:value={config.metadata_sectors}
                  onchange={onSyncVisualToYaml}
                />
              </div>
              <div class="space-y-1.5">
                <Label for="header-size">Header Bytes</Label>
                <Input
                  id="header-size"
                  type="number"
                  min={1}
                  max={4}
                  bind:value={config.header_size}
                  onchange={onSyncVisualToYaml}
                />
              </div>
            </div>

            <div class="space-y-2">
              <div class="flex items-center justify-between">
                <Label>Bad-Sector Blacklist Capacity</Label>
                <Badge variant="outline">{config.max_bad_sectors} LBAs</Badge>
              </div>
              <Slider
                bind:value={config.max_bad_sectors}
                min={16}
                max={255}
                step={16}
                onValueChange={onSyncVisualToYaml}
              />
            </div>
          </CardContent>
        </Card>

        <!-- Data Schemas Card -->
        <Card class="flex flex-col">
          <CardHeader class="flex-row items-center justify-between">
            <div>
              <CardTitle>Typed Record Schemas</CardTitle>
              <CardDescription>
                Each type gets a unique Format v5 <code>id</code> + C pack/unpack helpers
              </CardDescription>
            </div>
            <Button variant="accent" size="sm" onclick={addDataType}>
              <Plus size={13} /> Add Type
            </Button>
          </CardHeader>

          <CardContent class="space-y-4">
            {#each config.data_types as dt, dtIndex}
              <div class="rounded-xl border border-border bg-muted/30 p-4 space-y-3">
                <div class="flex items-end gap-2">
                  <div class="flex-1 space-y-1">
                    <Label for="struct-name-{dtIndex}">Struct Name</Label>
                    <Input
                      id="struct-name-{dtIndex}"
                      bind:value={dt.name}
                      oninput={onSyncVisualToYaml}
                    />
                  </div>
                  <div class="w-20 space-y-1">
                    <Label for="struct-id-{dtIndex}">Type ID</Label>
                    <Input
                      id="struct-id-{dtIndex}"
                      type="number"
                      min={1}
                      max={255}
                      value={dt.id ?? dtIndex + 1}
                      onchange={(e) => {
                        dt.id = Number((e.currentTarget as HTMLInputElement).value) || dtIndex + 1;
                        onSyncVisualToYaml();
                      }}
                    />
                  </div>
                  <Button
                    variant="ghost"
                    size="icon"
                    class="text-destructive hover:bg-destructive/10"
                    onclick={() => removeDataType(dtIndex)}
                    title="Remove data type"
                  >
                    <Trash2 size={14} />
                  </Button>
                </div>

                <div class="space-y-2">
                  <div class="flex items-center justify-between">
                    <Label>Wire Fields</Label>
                    <Button variant="ghost" size="sm" class="h-7 px-2 text-[10px]" onclick={() => addField(dtIndex)}>
                      <Plus size={11} /> Add Field
                    </Button>
                  </div>

                  {#each dt.fields as field, fIndex}
                    <div class="flex items-center gap-2">
                      <Input
                        placeholder="field_name"
                        class="flex-1 h-8 text-[11px]"
                        bind:value={field.name}
                        oninput={onSyncVisualToYaml}
                      />
                      <Select
                        ariaLabel="Field wire type"
                        value={field.type}
                        options={FIELD_TYPES}
                        onValueChange={(v) => {
                          field.type = v;
                          onSyncVisualToYaml();
                        }}
                        class="w-36 h-8 text-[10px]"
                      />
                      <Button
                        variant="ghost"
                        size="icon"
                        class="h-8 w-8 text-muted-foreground hover:text-destructive"
                        onclick={() => removeField(dtIndex, fIndex)}
                        title="Remove field"
                      >
                        <Trash2 size={13} />
                      </Button>
                    </div>
                  {/each}

                  {#if dt.fields.length === 0}
                    <div class="rounded-lg border border-dashed border-border py-3 text-center text-[10px] text-muted-foreground uppercase font-bold">
                      No fields defined
                    </div>
                  {/if}
                </div>
              </div>
            {/each}

            {#if config.data_types.length === 0}
              <div class="flex flex-col items-center justify-center rounded-xl border-2 border-dashed border-border py-12 text-muted-foreground/60 gap-2">
                <Database size={28} />
                <span class="text-[10px] font-black uppercase tracking-widest">No Data Types</span>
              </div>
            {/if}
          </CardContent>
        </Card>
      </div>
    {:else}
      <Card class="h-full flex flex-col">
        <CardHeader class="flex-row items-center justify-between pb-2">
          <div class="flex items-center gap-2">
            <FileCode2 size={15} class="text-primary" />
            <CardTitle>zinf.yaml (Format v5 Schema)</CardTitle>
          </div>
          <Badge variant="outline">Live Sync</Badge>
        </CardHeader>
        <CardContent class="flex-1 flex flex-col">
          <Textarea
            class="flex-1 min-h-[380px] resize-none leading-relaxed font-mono text-xs"
            spellcheck={false}
            bind:value={yamlText}
            oninput={onSyncYamlToVisual}
          />
        </CardContent>
      </Card>
    {/if}
  </div>

  <footer class="h-18 border-t border-border bg-secondary/50 px-6 flex items-center justify-between gap-4 shrink-0">
    <div class="flex-1 max-w-lg">
      {#if yamlSaveMsg}
        <Alert
          variant={yamlSaveMsg.toLowerCase().includes("success") ? "success" : "destructive"}
          class="py-2"
        >
          {#if yamlSaveMsg.toLowerCase().includes("success")}
            <CheckCircle2 size={14} class="shrink-0" />
          {:else}
            <AlertCircle size={14} class="shrink-0" />
          {/if}
          <span class="font-bold uppercase tracking-wider text-[10px]">{yamlSaveMsg}</span>
        </Alert>
      {/if}
    </div>
    <Button variant="default" size="lg" onclick={onSaveAndRegenerate} disabled={yamlSaving}>
      {yamlSaving ? "Regenerating..." : "Save YAML & Regenerate C API"}
    </Button>
  </footer>
</div>
