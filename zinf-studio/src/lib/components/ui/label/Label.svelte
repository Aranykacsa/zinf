<script lang="ts">
  import { Label as BitsLabel } from "bits-ui";
  import type { Snippet } from "svelte";
  import { cn } from "$lib/utils";

  interface Props {
    for?: string;
    class?: string;
    children?: Snippet;
  }

  let { for: htmlFor, class: className = "", children }: Props = $props();
</script>

<BitsLabel.Root
  for={htmlFor}
  class={cn(
    "text-[10px] font-black uppercase tracking-widest text-muted-foreground leading-none peer-disabled:cursor-not-allowed peer-disabled:opacity-70",
    className
  )}
>
  {@render children?.()}
</BitsLabel.Root>
