<script lang="ts">
  import { Tabs as BitsTabs } from "bits-ui";
  import type { Snippet } from "svelte";
  import { cn } from "$lib/utils";

  interface Props {
    class?: string;
    children?: Snippet;
  }

  let { class: className = "", children }: Props = $props();
</script>

<BitsTabs.List
  class={cn(
    "inline-flex items-center justify-center rounded-xl border border-border bg-background/70 p-1 text-muted-foreground shadow-inner gap-1",
    className
  )}
>
  {@render children?.()}
</BitsTabs.List>
