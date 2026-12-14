<script lang="ts">
  import type { HTMLTableAttributes } from "svelte/elements";
  import type { Snippet } from "svelte";
  import { cn } from "$lib/utils";
  let { class: className = "", children, ...rest }: HTMLTableAttributes & { class?: string; children?: Snippet } = $props();
</script>

<div class="relative w-full overflow-auto rounded-xl border border-border bg-card">
  <table class={cn("w-full caption-bottom text-xs border-collapse", className)} {...rest}>
    {@render children?.()}
  </table>
</div>
