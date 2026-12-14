<script lang="ts">
  import { Slider as BitsSlider } from "bits-ui";
  import { cn } from "$lib/utils";

  interface Props {
    value: number;
    min?: number;
    max?: number;
    step?: number;
    onValueChange?: (v: number) => void;
    class?: string;
  }

  let {
    value = $bindable(),
    min = 0,
    max = 100,
    step = 1,
    onValueChange,
    class: className = "",
  }: Props = $props();
</script>

<BitsSlider.Root
  type="single"
  bind:value
  {min}
  {max}
  {step}
  onValueChange={(v) => onValueChange?.(v)}
  class={cn("relative flex w-full touch-none select-none items-center py-2", className)}
>
  {#snippet children({ thumbs })}
    <span class="relative h-2 w-full grow overflow-hidden rounded-full bg-secondary border border-border">
      <BitsSlider.Range class="absolute h-full bg-primary" />
    </span>
    {#each thumbs as thumb (thumb)}
      <BitsSlider.Thumb
        index={thumb}
        class="block h-5 w-5 rounded-md border-2 border-card bg-primary shadow-sm transition-transform hover:scale-105 focus-visible:outline-none focus-visible:ring-2 focus-visible:ring-ring cursor-pointer"
      />
    {/each}
  {/snippet}
</BitsSlider.Root>
