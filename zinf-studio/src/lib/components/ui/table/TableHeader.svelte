<script lang="ts">
  import type { HTMLAttributes } from "svelte/elements";
  import type { Snippet } from "svelte";
  import { cn } from "$lib/utils";
  let { class: className = "", children, ...rest }: HTMLAttributes<HTMLTableSectionElement> & { class?: string; children?: Snippet } = $props();
</script>

<thead class={cn("bg-secondary/70 sticky top-0 z-10 [&_tr]:border-b", className)} {...rest}>
  {@render children?.()}
</thead>
