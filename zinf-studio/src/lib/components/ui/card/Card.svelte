<script lang="ts">
  import type { HTMLAttributes } from "svelte/elements";
  import type { Snippet } from "svelte";
  import { cn } from "$lib/utils";

  interface Props extends HTMLAttributes<HTMLDivElement> {
    class?: string;
    children?: Snippet;
  }

  let { class: className = "", children, ...rest }: Props = $props();
</script>

<div
  class={cn(
    "rounded-xl border border-border bg-card text-card-foreground shadow-xs",
    className
  )}
  {...rest}
>
  {@render children?.()}
</div>
