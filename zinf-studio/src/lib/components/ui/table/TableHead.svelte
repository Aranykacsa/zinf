<script lang="ts">
  import type { HTMLThAttributes } from "svelte/elements";
  import type { Snippet } from "svelte";
  import { cn } from "$lib/utils";
  let { class: className = "", children, ...rest }: HTMLThAttributes & { class?: string; children?: Snippet } = $props();
</script>

<th
  class={cn(
    "h-10 px-3 text-left align-middle text-[10px] font-black uppercase tracking-widest text-primary border-b border-primary/20 whitespace-nowrap",
    className
  )}
  {...rest}
>
  {@render children?.()}
</th>
