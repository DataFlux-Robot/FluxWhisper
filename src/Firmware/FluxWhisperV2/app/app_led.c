#include "app_led.h"
#include "app_level.h"
#include "app_power.h"
#include "bsp_clock.h"
#include "bsp_gpio.h"

static uint32_t s_last_led_ms = 0;

/* Temporary visual notification overlay (e.g., KEY1 short-press sense hint / long-press all-off) */
static bool     s_ovr_active = false;
static bool     s_ovr_r = false;
static bool     s_ovr_g = false;
static bool     s_ovr_b = false;
static uint32_t s_ovr_start_ms = 0;
static uint32_t s_ovr_dur_ms = 0;
static uint32_t s_ovr_half_period_ms = 125U; /* 4 Hz default */

void app_led_init(void)
{
    bsp_led_rgb_set(false, false, false);
    bsp_led_d6_set(bsp_ext_en_get(2U));
    s_last_led_ms = bsp_millis();
    s_ovr_active = false;
}

void app_led_hint_sense(app_sense_suggest_t suggested, uint32_t duration_ms)
{
    s_ovr_r = false;
    s_ovr_g = false;
    s_ovr_b = false;
    s_ovr_half_period_ms = 125U; /* 4 Hz clear hint blink */

    switch (suggested) {
        case SENSE_SUGGEST_1V8:
            s_ovr_b = true; /* Blue = 1.8V */
            break;
        case SENSE_SUGGEST_3V3:
            s_ovr_g = true; /* Green = 3.3V */
            break;
        case SENSE_SUGGEST_5V0:
            s_ovr_r = true; /* Red = 5.0V */
            break;
        case SENSE_SUGGEST_INVALID:
        case SENSE_SUGGEST_CONFLICT:
            s_ovr_r = true;
            s_ovr_b = true; /* Purple fast blink = invalid/conflict */
            s_ovr_half_period_ms = 80U;
            break;
        case SENSE_SUGGEST_NONE:
        default:
            s_ovr_r = true;
            s_ovr_g = true;
            s_ovr_b = true; /* White = no target detected */
            break;
    }

    s_ovr_start_ms = bsp_millis();
    s_ovr_dur_ms   = duration_ms;
    s_ovr_active   = true;
}

void app_led_notify_all_off(void)
{
    /* Quick 600 ms white 3-pulse confirmation */
    s_ovr_r = true;
    s_ovr_g = true;
    s_ovr_b = true;
    s_ovr_half_period_ms = 100U;
    s_ovr_start_ms = bsp_millis();
    s_ovr_dur_ms   = 600U;
    s_ovr_active   = true;
}

void app_led_poll(void)
{
    uint32_t now = bsp_millis();
    if ((uint32_t)(now - s_last_led_ms) < 10U) {
        return;
    }
    s_last_led_ms = now;

    /* D6 strictly mirrors EXT_EN2 */
    bsp_led_d6_set(bsp_ext_en_get(2U));

    if (s_ovr_active) {
        uint32_t elapsed = (uint32_t)(now - s_ovr_start_ms);
        if (elapsed < s_ovr_dur_ms) {
            bool on = ((elapsed / s_ovr_half_period_ms) % 2U) == 0U;
            if (on) {
                bsp_led_rgb_set(s_ovr_r, s_ovr_g, s_ovr_b);
            } else {
                bsp_led_rgb_set(false, false, false);
            }
            return;
        }
        s_ovr_active = false;
    }

    bool fault = app_level_has_any_fault() || app_power_has_any_fault();
    bsp_sw2_pos_t sw = app_level_get_sw_pos();
    bsp_rail_t rail  = app_level_get_active_rail();
    bool oe          = app_level_get_oe();

    /* Base RGB color from output level:
     *   5.0V -> Red
     *   3.3V -> Green
     *   1.8V -> Blue
     *   AUTO waiting / sensing -> White (R+G+B)
     *   OFF -> none
     */
    bool r = false, g = false, b = false;
    switch (rail) {
        case BSP_RAIL_5V0: r = true; break;
        case BSP_RAIL_3V3: g = true; break;
        case BSP_RAIL_1V8: b = true; break;
        default:
            if (sw == BSP_SW2_AUTO) {
                r = true;
                g = true;
                b = true; /* White = auto waiting/sensing */
            }
            break;
    }

    bool led_on = false;
    if (fault) {
        /* 5 Hz fast blink (100 ms ON / 100 ms OFF) */
        if (!r && !g && !b) {
            r = true; /* Red fault indicator when rail is off */
        }
        led_on = ((now / 100U) % 2U) == 0U;
    } else if (rail != BSP_RAIL_OFF && oe) {
        /* Ready & OE enabled -> solid ON */
        led_on = true;
    } else if (r || g || b) {
        /* Ready with OE disabled (safe standby) or AUTO waiting -> 1 Hz slow blink */
        led_on = ((now / 500U) % 2U) == 0U;
    }

    if (led_on) {
        bsp_led_rgb_set(r, g, b);
    } else {
        bsp_led_rgb_set(false, false, false);
    }
}
