#include "at32f435_437_int.h"
#include "bsp_clock.h"
#include "bsp_gpio.h"

void NMI_Handler(void)
{
}

void HardFault_Handler(void)
{
    /* Fail-safe: immediately force OE off and external power off */
    bsp_gpio_early_safe_init();
    while (1) {
        /* Wait for IWDG reset */
    }
}

void MemManage_Handler(void)
{
    bsp_gpio_early_safe_init();
    while (1) {
    }
}

void BusFault_Handler(void)
{
    bsp_gpio_early_safe_init();
    while (1) {
    }
}

void UsageFault_Handler(void)
{
    bsp_gpio_early_safe_init();
    while (1) {
    }
}

void SVC_Handler(void)
{
}

void DebugMon_Handler(void)
{
}

void PendSV_Handler(void)
{
}

void SysTick_Handler(void)
{
    bsp_clock_systick_isr();
}
