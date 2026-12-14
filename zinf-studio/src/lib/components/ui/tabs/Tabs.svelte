<script lang="ts">
  import { Tabs as BitsTabs } from "bits-ui";
  import type { Snippet } from "svelte";
  import { cn } from "$lib/utils";

  interface Props {
    value: string;
    onValueChange?: (v: string) => void;
    class?: string;
    children?: Snippet;
  }

  let {
    value = $bindable(),
    onValueChange,
    class: className = "",
    children,
  }: Props = $props();
</script>

<BitsTabs.Root
  bind:value
  onValueChange={(v) => onValueChange?.(v)}
  class={cn("flex flex-col", className)}
>
  {@render children?.()}
</BitsTabs.Root>
