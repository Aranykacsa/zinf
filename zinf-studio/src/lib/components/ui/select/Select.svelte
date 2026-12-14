<script lang="ts">
  import { Select as BitsSelect } from "bits-ui";
  import { Check, ChevronDown } from "lucide-svelte";
  import { cn } from "$lib/utils";

  export interface SelectOption {
    value: string;
    label: string;
  }

  interface Props {
    value: string;
    options: SelectOption[];
    placeholder?: string;
    disabled?: boolean;
    ariaLabel?: string;
    onValueChange?: (v: string) => void;
    class?: string;
  }

  let {
    value = $bindable(),
    options,
    placeholder = "Select...",
    disabled = false,
    ariaLabel,
    onValueChange,
    class: className = "",
  }: Props = $props();

  let selectedLabel = $derived(
    options.find((o) => o.value === value)?.label ?? placeholder
  );
</script>

<BitsSelect.Root
  type="single"
  bind:value
  {disabled}
  items={options}
  onValueChange={(v) => onValueChange?.(v)}
>
  <BitsSelect.Trigger
    aria-label={ariaLabel}
    class={cn(
      "inline-flex h-9 items-center justify-between gap-2 rounded-lg border border-input bg-card px-3 py-1.5 text-[11px] font-bold uppercase tracking-wider text-foreground shadow-xs transition-colors hover:bg-muted/60 focus-visible:border-ring focus-visible:outline-none disabled:cursor-not-allowed disabled:opacity-40 cursor-pointer",
      className
    )}
  >
    <span class="truncate">{selectedLabel}</span>
    <ChevronDown size={13} class="shrink-0 opacity-60" />
  </BitsSelect.Trigger>
  <BitsSelect.Portal>
    <BitsSelect.Content
      sideOffset={4}
      class="z-50 min-w-[var(--bits-select-anchor-width)] overflow-hidden rounded-lg border border-border bg-popover p-1 text-popover-foreground shadow-lg"
    >
      <BitsSelect.Viewport class="max-h-60 overflow-y-auto">
        {#each options as opt (opt.value)}
          <BitsSelect.Item
            value={opt.value}
            label={opt.label}
            class="relative flex w-full cursor-pointer select-none items-center justify-between rounded-md py-1.5 px-2.5 text-[11px] font-bold uppercase tracking-wider outline-none data-[highlighted]:bg-secondary data-[highlighted]:text-foreground data-[disabled]:pointer-events-none data-[disabled]:opacity-50"
          >
            {#snippet children({ selected })}
              <span class="truncate">{opt.label}</span>
              {#if selected}
                <Check size={12} class="text-accent shrink-0 ml-2" />
              {/if}
            {/snippet}
          </BitsSelect.Item>
        {/each}
      </BitsSelect.Viewport>
    </BitsSelect.Content>
  </BitsSelect.Portal>
</BitsSelect.Root>
