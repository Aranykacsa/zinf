<script lang="ts">
  import type { HTMLAttributes } from "svelte/elements";
  import type { Snippet } from "svelte";
  import { cn } from "$lib/utils";

  export type AlertVariant = "default" | "destructive" | "warning" | "success";

  interface Props extends HTMLAttributes<HTMLDivElement> {
    variant?: AlertVariant;
    class?: string;
    children?: Snippet;
  }

  let {
    variant = "default",
    class: className = "",
    children,
    ...rest
  }: Props = $props();

  const variantClasses: Record<AlertVariant, string> = {
    default: "border-border bg-card text-foreground",
    destructive: "border-destructive/40 bg-destructive/10 text-destructive",
    warning: "border-warning/40 bg-warning/10 text-warning",
    success: "border-accent/30 bg-accent/10 text-accent",
  };
</script>

<div
  role="alert"
  class={cn(
    "relative w-full rounded-xl border px-4 py-3 text-xs flex items-start gap-3",
    variantClasses[variant],
    className
  )}
  {...rest}
>
  {@render children?.()}
</div>
