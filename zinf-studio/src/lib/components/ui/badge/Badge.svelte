<script lang="ts">
  import type { HTMLAttributes } from "svelte/elements";
  import type { Snippet } from "svelte";
  import { cn } from "$lib/utils";

  export type BadgeVariant =
    | "default"
    | "secondary"
    | "outline"
    | "accent"
    | "destructive"
    | "warning";

  interface Props extends HTMLAttributes<HTMLSpanElement> {
    variant?: BadgeVariant;
    class?: string;
    children?: Snippet;
  }

  let {
    variant = "default",
    class: className = "",
    children,
    ...rest
  }: Props = $props();

  const variantClasses: Record<BadgeVariant, string> = {
    default: "border-transparent bg-primary text-primary-foreground",
    secondary: "border-transparent bg-secondary text-secondary-foreground",
    outline: "border-border bg-card text-foreground",
    accent: "border-accent/20 bg-accent/10 text-accent",
    destructive: "border-destructive/20 bg-destructive/10 text-destructive",
    warning: "border-warning/30 bg-warning/10 text-warning",
  };
</script>

<span
  class={cn(
    "inline-flex items-center gap-1 rounded-md border px-2 py-0.5 text-[10px] font-bold uppercase tracking-wider transition-colors",
    variantClasses[variant],
    className
  )}
  {...rest}
>
  {@render children?.()}
</span>
