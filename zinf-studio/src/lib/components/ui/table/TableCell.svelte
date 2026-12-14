<script lang="ts">
  import type { HTMLTdAttributes } from "svelte/elements";
  import type { Snippet } from "svelte";
  import { cn } from "$lib/utils";
  let { class: className = "", children, ...rest }: HTMLTdAttributes & { class?: string; children?: Snippet } = $props();
</script>

<td class={cn("px-3 py-2 align-middle whitespace-nowrap", className)} {...rest}>
  {@render children?.()}
</td>
