<script lang="ts">
  import type { HTMLAttributes } from "svelte/elements";
  import type { Snippet } from "svelte";
  import { cn } from "$lib/utils";
  let { class: className = "", children, ...rest }: HTMLAttributes<HTMLTableRowElement> & { class?: string; children?: Snippet } = $props();
</script>

<tr class={cn("border-b border-border/50 transition-colors hover:bg-muted/60", className)} {...rest}>
  {@render children?.()}
</tr>
