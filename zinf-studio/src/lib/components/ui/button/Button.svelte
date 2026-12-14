<script lang="ts">
  import type { HTMLButtonAttributes } from "svelte/elements";
  import type { Snippet } from "svelte";
  import { cn } from "$lib/utils";

  export type ButtonVariant =
    | "default"
    | "secondary"
    | "outline"
    | "ghost"
    | "destructive"
    | "accent";
  export type ButtonSize = "default" | "sm" | "lg" | "icon";

  interface Props extends HTMLButtonAttributes {
    variant?: ButtonVariant;
    size?: ButtonSize;
    class?: string;
    children?: Snippet;
  }

  let {
    variant = "default",
    size = "default",
    class: className = "",
    type = "button",
    children,
    ...rest
  }: Props = $props();

  const variantClasses: Record<ButtonVariant, string> = {
    default:
      "bg-primary text-primary-foreground shadow-sm hover:bg-foreground active:translate-y-px",
    secondary:
      "bg-secondary text-secondary-foreground shadow-sm hover:bg-secondary/80",
    outline:
      "border border-border bg-card text-foreground shadow-sm hover:bg-muted hover:text-foreground active:translate-y-px",
    ghost:
      "text-muted-foreground hover:bg-muted hover:text-foreground",
    destructive:
      "bg-destructive text-destructive-foreground shadow-sm hover:bg-destructive/90 active:translate-y-px",
    accent:
      "bg-accent text-accent-foreground shadow-sm hover:bg-accent/90 active:translate-y-px",
  };

  const sizeClasses: Record<ButtonSize, string> = {
    default: "h-9 px-4 py-2 text-xs",
    sm: "h-8 rounded-md px-3 text-[11px]",
    lg: "h-10 rounded-lg px-6 text-xs",
    icon: "h-8 w-8 p-0",
  };
</script>

<button
  {type}
  class={cn(
    "inline-flex items-center justify-center gap-2 whitespace-nowrap rounded-lg font-bold uppercase tracking-wider transition-all cursor-pointer disabled:pointer-events-none disabled:opacity-40",
    variantClasses[variant],
    sizeClasses[size],
    className
  )}
  {...rest}
>
  {@render children?.()}
</button>
