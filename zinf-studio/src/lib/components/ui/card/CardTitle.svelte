<script lang="ts">
  import type { HTMLAttributes } from "svelte/elements";
  import type { Snippet } from "svelte";
  import { cn } from "$lib/utils";
  let { class: className = "", children, ...rest }: HTMLAttributes<HTMLHeadingElement> & { class?: string; children?: Snippet } = $props();
</script>

<h3 class={cn("text-xs font-black uppercase tracking-widest leading-none text-foreground", className)} {...rest}>
  {@render children?.()}
</h3>
