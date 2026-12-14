<script lang="ts">
  import { Tabs as BitsTabs } from "bits-ui";
  import type { Snippet } from "svelte";
  import { cn } from "$lib/utils";

  interface Props {
    value: string;
    class?: string;
    children?: Snippet;
  }

  let { value, class: className = "", children }: Props = $props();
</script>

<BitsTabs.Content {value} class={cn("focus-visible:outline-none", className)}>
  {@render children?.()}
</BitsTabs.Content>
