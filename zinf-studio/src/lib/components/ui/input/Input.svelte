<script lang="ts">
  import type { HTMLInputAttributes } from "svelte/elements";
  import { cn } from "$lib/utils";

  interface Props extends HTMLInputAttributes {
    value?: string | number;
    class?: string;
  }

  let {
    value = $bindable(),
    class: className = "",
    ...rest
  }: Props = $props();
</script>

<input
  bind:value
  class={cn(
    "flex h-9 w-full rounded-lg border border-input bg-card px-3 py-1.5 text-xs font-mono font-semibold text-foreground shadow-xs transition-colors placeholder:text-muted-foreground/60 focus-visible:border-ring focus-visible:outline-none disabled:cursor-not-allowed disabled:opacity-50",
    className
  )}
  {...rest}
/>
