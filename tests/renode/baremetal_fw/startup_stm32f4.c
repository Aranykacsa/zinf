#include <stdint.h>

extern uint32_t _estack;
extern uint32_t _sidata;
extern uint32_t _sdata;
extern uint32_t _edata;
extern uint32_t _sbss;
extern uint32_t _ebss;

int main(void);
void EXTI0_IRQHandler(void) __attribute__((weak, alias("Default_Handler")));

void Default_Handler(void) {
    for (;;) { __asm__ volatile("wfi"); }
}

void Reset_Handler(void) {
    /* Enable FPU (CP10 and CP11 full access in CPACR 0xE000ED88) */
    *(volatile uint32_t *)0xE000ED88u |= (0xFu << 20);
    __asm__ volatile("dsb; isb");

    /* Copy .data from Flash to SRAM */
    uint32_t *src = &_sidata;
    uint32_t *dst = &_sdata;
    while (dst < &_edata) *dst++ = *src++;

    /* Zero .bss */
    dst = &_sbss;
    while (dst < &_ebss) *dst++ = 0u;

    (void)main();
    for (;;) { __asm__ volatile("wfi"); }
}

typedef void (*isr_fn_t)(void);

__attribute__((section(".isr_vector"), used))
const isr_fn_t g_pfnVectors[] = {
    (isr_fn_t)(uintptr_t)&_estack,
    Reset_Handler,
    Default_Handler, /* NMI */
    Default_Handler, /* HardFault */
    Default_Handler, /* MemManage */
    Default_Handler, /* BusFault */
    Default_Handler, /* UsageFault */
    0, 0, 0, 0,
    Default_Handler, /* SVCall */
    Default_Handler, /* DebugMon */
    0,
    Default_Handler, /* PendSV */
    Default_Handler, /* SysTick */
    /* External IRQs 0..6 */
    Default_Handler, /* IRQ 0: WWDG */
    Default_Handler, /* IRQ 1: PVD */
    Default_Handler, /* IRQ 2: TAMP_STAMP */
    Default_Handler, /* IRQ 3: RTC_WKUP */
    Default_Handler, /* IRQ 4: FLASH */
    Default_Handler, /* IRQ 5: RCC */
    EXTI0_IRQHandler /* IRQ 6: EXTI0 — triggered via NVIC->STIR for ISR submission test */
};
