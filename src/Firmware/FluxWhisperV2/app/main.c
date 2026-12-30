#include "at32f435_437.h"
#include "bsp_adc_sense.h"
#include "bsp_adc_sync.h"
#include "bsp_clock.h"
#include "bsp_flash.h"
#include "bsp_gpio.h"
#include "bsp_sram_ext.h"
#include "bsp_uart.h"

#include "app_cmd.h"
#include "app_energy.h"
#include "app_led.h"
#include "app_level.h"
#include "app_power.h"
#include "app_wave.h"

static void handle_key1_events(void)
{
    bsp_key_evt_t evt = bsp_key1_pop_event();
    if (evt == BSP_KEY_EVT_NONE) {
        return;
    }

    if (evt == BSP_KEY_EVT_SHORT) {
        bsp_sw2_pos_t sw = app_level_get_sw_pos();
        if (sw == BSP_SW2_AUTO) {
            /* SW2 is AUTO: re-run auto level sensing and apply detected rail */
            app_sense_result_t res;
            app_level_err_t err = app_level_auto(SENSE_SRC_ALL, false, &res);
            bsp_log("[KEY1] Short press (AUTO): src=%s mv=%lu -> rail=%s err=%d\r\n",
                    res.picked_src ? res.picked_src : "none",
                    (unsigned long)res.picked_mv,
                    app_level_rail_str(app_level_get_active_rail()),
                    (int)err);
        } else {
            /* SW2 is manual: sense target level without driving output and blink hint color */
            bool prev_oe = app_level_get_oe();
            if (prev_oe) {
                (void)app_level_set_oe(false);
                bsp_delay_ms(2U);
            }
            app_sense_result_t res;
            app_level_sense(SENSE_SRC_ALL, &res);

            /* Restore OE only if it was on and sensed rail does not conflict with manual rail */
            if (prev_oe) {
                bsp_rail_t cur_rail = app_level_get_active_rail();
                bool conflict = ((res.suggested == SENSE_SUGGEST_1V8 && cur_rail != BSP_RAIL_1V8) ||
                                 (res.suggested == SENSE_SUGGEST_3V3 && cur_rail != BSP_RAIL_3V3) ||
                                 (res.suggested == SENSE_SUGGEST_5V0 && cur_rail != BSP_RAIL_5V0) ||
                                 res.suggested == SENSE_SUGGEST_INVALID ||
                                 res.suggested == SENSE_SUGGEST_CONFLICT);
                if (!conflict) {
                    (void)app_level_set_oe(true);
                }
            }

            /* Blink detected rail color for 3 seconds (Blue=1.8V, Green=3.3V, Red=5.0V, White=none) */
            app_led_hint_sense(res.suggested, 3000U);
            bsp_log("[KEY1] Short press (MANUAL %s): sense src=%s mv=%lu -> suggest=%s (3s blink hint)\r\n",
                    app_level_sw_str(sw),
                    res.picked_src ? res.picked_src : "none",
                    (unsigned long)res.picked_mv,
                    app_level_suggest_str(res.suggested));
        }
    } else if (evt == BSP_KEY_EVT_LONG) {
        /* Long press (>= 1.2 s): emergency shutdown of ALL outputs (EXT_EN1/2, D6, OE, VCC_AUTO) */
        app_wave_abort();
        app_power_force_all_off();
        (void)app_level_set_oe(false);
        if (app_level_get_sw_pos() == BSP_SW2_AUTO) {
            (void)app_level_set_auto_rail(BSP_RAIL_OFF);
        }
        app_led_notify_all_off();
        bsp_log("[KEY1] Long press -> ALL outputs (EXT_EN1/2, D6, OE, VCC_AUTO) forced OFF\r\n");
    }
}

int main(void)
{
    /* 1. 12 MHz HEXT -> 288 MHz PLL + 1 ms SysTick + DWT */
    bsp_clock_init();

    /* 2. Full GPIO init (OE=1 Hi-Z, VCC_AUTO=OFF, EXT_EN1/2=OFF, D6=OFF) */
    bsp_gpio_init();

    /* 3. Debug log UART (USART1 115200) & Host protocol UART (UART7 fixed 6 Mbps DMA) */
    bsp_debug_uart_init(115200U);
    bsp_uart7_init(6000000U);

    bsp_log("\r\n========================================\r\n");
    bsp_log("FluxWhisperV2 AT32F435 Firmware v%s\r\n", FW_VERSION_STR);
    bsp_log("SCLK: %lu Hz | SRAM: %u KB | WDT reset: %u\r\n",
            (unsigned long)system_core_clock,
            (unsigned)bsp_sram_get_size_kb(),
            bsp_was_wdt_reset() ? 1U : 0U);

    /* 4. Verify 448 KB upper SRAM buffer accessibility */
    bool sram_ok = bsp_sram_self_test(g_wave_buf, WAVE_BUF_WORDS);
    bsp_log("448 KB wave buffer (0x%08lX..0x%08lX) self-test: %s\r\n",
            (unsigned long)(uintptr_t)&g_wave_buf[0],
            (unsigned long)(uintptr_t)&g_wave_buf[WAVE_BUF_WORDS - 1U],
            sram_ok ? "PASS" : "FAIL");

    /* 5. Load persistent configuration from Flash (0x0803F000) */
    bool cfg_loaded = bsp_flash_cfg_load();
    bsp_log("Flash config load: %s\r\n", cfg_loaded ? "VALID" : "DEFAULTS");

    /* 6. Initialize ADCs (ADC1+ADC2 sync + ADC3 sense) */
    bsp_adc_sync_init();
    bsp_adc_sense_init();

    /* 7. Initialize application modules */
    app_energy_init();
    app_power_init();
    app_level_init();
    app_wave_init();
    app_led_init();
    app_cmd_init();

    /* Register ADC ISR callbacks and start 1 kHz background monitoring */
    bsp_adc_sync_register_callbacks(app_power_1khz_isr, app_wave_block_isr);
    bsp_adc_sync_start_normal();

    /* 8. Start hardware IWDG (2000 ms timeout) */
    bsp_iwdg_init(2000U);

    bsp_log("Init complete. OE=%u, SW2=%s, Vport=%lu mV\r\n",
            bsp_oe_get() ? 1U : 0U,
            app_level_sw_str(app_level_get_sw_pos()),
            (unsigned long)app_level_get_vport_mv());

    /* Bare-metal non-blocking main loop */
    while (1) {
        /* 1. Highest priority: UART7 command parser & JSON response */
        app_cmd_poll();

        /* 2. Waveform capture pre-trigger/post-trigger & binary upload */
        app_wave_poll();

        /* 3. Dual power channel state machine, power-cycle & D6 sync */
        app_power_poll();

        /* 4. 5 ms SW2 scan, VCC_PORT feedback & VTref hot-plug guard */
        app_level_poll();

        /* 5. 10 ms RGB LED1 & D6 refresh */
        app_led_poll();

        /* 6. KEY1 debounce & short/long press actions, Agent lease watchdog & IWDG feed */
        bsp_key_poll();
        handle_key1_events();
        app_lease_poll();
        bsp_iwdg_feed();
    }
}
