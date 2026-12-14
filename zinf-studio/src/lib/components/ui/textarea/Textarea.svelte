<script lang="ts">
  import type { HTMLTextareaAttributes } from "svelte/elements";
  import { cn } from "$lib/utils";

  interface Props extends HTMLTextareaAttributes {
    value?: string;
    class?: string;
  }

  let {
    value = $bindable(""),
    class: className = "",
    ...rest
  }: Props = $props();
</script>

<textarea
  bind:value
  class={cn(
    "flex min-h-[80px] w-full rounded-lg border border-input bg-card px-3 py-2 text-xs font-mono font-medium text-foreground shadow-xs placeholder:text-muted-foreground/60 focus-visible:border-ring focus-visible:outline-none disabled:cursor-not-allowed disabled:opacity-50",
    className
  )}
  {...rest}
></textarea>
