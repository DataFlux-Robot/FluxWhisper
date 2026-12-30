#include "bsp_clock.h"
#include "at32f435_437.h"
#include <stdio.h>

static volatile uint32_t s_tick_ms = 0;
static bool s_wdt_reset = false;

void bsp_clock_init(void)
{
    /* Record reset cause before resetting flags */
    if (crm_flag_get(CRM_WDT_RESET_FLAG) != RESET) {
        s_wdt_reset = true;
    }
    crm_flag_clear(CRM_ALL_RESET_FLAG);

    /* Reset CRM */
    crm_reset();

    /* Enable PWC clock and raise LDO to 1.3V for 288 MHz operation */
    crm_periph_clock_enable(CRM_PWC_PERIPH_CLOCK, TRUE);
    pwc_ldo_output_voltage_set(PWC_LDO_OUTPUT_1V3);

    /* Flash clock divider = 3 for 288 MHz */
    flash_clock_divider_set(FLASH_CLOCK_DIV_3);

    /* Enable LICK for IWDG */
    crm_clock_source_enable(CRM_CLOCK_SOURCE_LICK, TRUE);
    while (crm_flag_get(CRM_LICK_STABLE_FLAG) != SET) {
    }

    /* Enable 12 MHz HEXT */
    crm_clock_source_enable(CRM_CLOCK_SOURCE_HEXT, TRUE);
    while (crm_hext_stable_wait() == ERROR) {
    }

    /* PLL = (12 MHz * 96) / (1 * 4) = 288 MHz */
    crm_pll_config(CRM_PLL_SOURCE_HEXT, 96, 1, CRM_PLL_FR_4);
    crm_clock_source_enable(CRM_CLOCK_SOURCE_PLL, TRUE);
    while (crm_flag_get(CRM_PLL_STABLE_FLAG) != SET) {
    }

    /* AHB = 288 MHz, APB1 = 144 MHz, APB2 = 144 MHz */
    crm_ahb_div_set(CRM_AHB_DIV_1);
    crm_apb2_div_set(CRM_APB2_DIV_2);
    crm_apb1_div_set(CRM_APB1_DIV_2);

    /* Auto-step switch to 288 MHz PLL */
    crm_auto_step_mode_enable(TRUE);
    crm_sysclk_switch(CRM_SCLK_PLL);
    while (crm_sysclk_switch_status_get() != CRM_SCLK_PLL) {
    }
    crm_auto_step_mode_enable(FALSE);

    system_core_clock_update();

    /* NVIC priority group 4: 4 bits preemption, 0 bits subpriority */
    nvic_priority_group_config(NVIC_PRIORITY_GROUP_4);

    /* 1 ms SysTick */
    SysTick_Config(system_core_clock / 1000U);
    NVIC_SetPriority(SysTick_IRQn, NVIC_EncodePriority(NVIC_GetPriorityGrouping(), 2, 0));

    /* Enable DWT CYCCNT for microsecond delays */
    CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
    DWT->CYCCNT = 0;
    DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
}

void bsp_clock_systick_isr(void)
{
    s_tick_ms++;
}

uint32_t bsp_millis(void)
{
    return s_tick_ms;
}

uint32_t bsp_micros(void)
{
    return DWT->CYCCNT / (system_core_clock / 1000000U);
}

void bsp_delay_us(uint32_t us)
{
    uint32_t start = DWT->CYCCNT;
    uint32_t ticks = us * (system_core_clock / 1000000U);
    while ((uint32_t)(DWT->CYCCNT - start) < ticks) {
    }
}

void bsp_delay_ms(uint32_t ms)
{
    uint32_t start = bsp_millis();
    while ((uint32_t)(bsp_millis() - start) < ms) {
    }
}

void bsp_iwdg_init(uint32_t timeout_ms)
{
    /* Pause WDT when halted under SWD debugger */
    debug_apb1_periph_mode_set(DEBUG_WDT_PAUSE, TRUE);

    /* LICK ~40 kHz; div 64 -> 625 Hz (1.6 ms/tick) */
    uint32_t reload = (timeout_ms * 40U) / 64U;
    if (reload < 10U) {
        reload = 10U;
    }
    if (reload > 4095U) {
        reload = 4095U;
    }

    wdt_register_write_enable(TRUE);
    wdt_divider_set(WDT_CLK_DIV_64);
    wdt_reload_value_set((uint16_t)reload);
    while (wdt_flag_get(WDT_DIVF_UPDATE_FLAG) != RESET) {
    }
    while (wdt_flag_get(WDT_RLDF_UPDATE_FLAG) != RESET) {
    }
    wdt_counter_reload();
    wdt_enable();
}

void bsp_iwdg_feed(void)
{
    wdt_counter_reload();
}

bool bsp_was_wdt_reset(void)
{
    return s_wdt_reset;
}

void bsp_get_uid_hex(char *out, size_t max_len)
{
    if (!out || max_len < 25U) {
        return;
    }
    uint32_t uid0 = *(const volatile uint32_t *)0x1FFFF7E8U;
    uint32_t uid1 = *(const volatile uint32_t *)0x1FFFF7ECU;
    uint32_t uid2 = *(const volatile uint32_t *)0x1FFFF7F0U;
    snprintf(out, max_len, "%08lX%08lX%08lX",
             (unsigned long)uid2, (unsigned long)uid1, (unsigned long)uid0);
}
