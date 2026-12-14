<script lang="ts">
  import { Tabs as BitsTabs } from "bits-ui";
  import type { Snippet } from "svelte";
  import { cn } from "$lib/utils";

  interface Props {
    value: string;
    disabled?: boolean;
    class?: string;
    children?: Snippet;
  }

  let { value, disabled = false, class: className = "", children }: Props = $props();
</script>

<BitsTabs.Trigger
  {value}
  {disabled}
  class={cn(
    "inline-flex items-center justify-center gap-2 whitespace-nowrap rounded-lg px-4 py-1.5 text-[11px] font-bold uppercase tracking-wider transition-all cursor-pointer disabled:pointer-events-none disabled:opacity-40 data-[state=active]:bg-primary data-[state=active]:text-primary-foreground data-[state=active]:shadow-sm hover:text-foreground",
    className
  )}
>
  {@render children?.()}
</BitsTabs.Trigger>
