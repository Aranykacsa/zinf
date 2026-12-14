<script lang="ts">
  import { Progress as BitsProgress } from "bits-ui";
  import { cn } from "$lib/utils";

  interface Props {
    value?: number;
    max?: number;
    class?: string;
    indicatorClass?: string;
  }

  let {
    value = 0,
    max = 100,
    class: className = "",
    indicatorClass = "",
  }: Props = $props();

  let pct = $derived(max > 0 ? Math.min(100, Math.max(0, (value / max) * 100)) : 0);
</script>

<BitsProgress.Root
  {value}
  {max}
  class={cn("relative h-2 w-full overflow-hidden rounded-full bg-secondary border border-border", className)}
>
  <div
    class={cn("h-full bg-primary transition-all duration-300", indicatorClass)}
    style="width: {pct}%"
  ></div>
</BitsProgress.Root>
