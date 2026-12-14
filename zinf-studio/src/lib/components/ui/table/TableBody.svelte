<script lang="ts">
  import type { HTMLAttributes } from "svelte/elements";
  import type { Snippet } from "svelte";
  import { cn } from "$lib/utils";
  let { class: className = "", children, ...rest }: HTMLAttributes<HTMLTableSectionElement> & { class?: string; children?: Snippet } = $props();
</script>

<tbody class={cn("[&_tr:last-child]:border-0 font-mono text-[11px]", className)} {...rest}>
  {@render children?.()}
</tbody>
