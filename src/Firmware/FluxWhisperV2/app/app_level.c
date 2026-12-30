#include "app_level.h"
#include "bsp_adc_sense.h"
#include "bsp_clock.h"
#include "bsp_flash.h"
#include <string.h>

#define SW2_POLL_PERIOD_MS       5U
#define SW2_DEBOUNCE_TICKS       4U    /* 20 ms */
#define VTREF_GUARD_TICKS        10U   /* 50 ms at 5 ms tick */
#define MANUAL_SENSE_DIV_TICKS   10U   /* 50 ms interval for manual interface sense */
#define MANUAL_MISMATCH_SET_CNT  3U    /* 150 ms persistent mismatch to warn */
#define MANUAL_MISMATCH_CLR_CNT  2U    /* 100 ms clean to auto-clear warning */
#define DISCHARGE_THRESH_MV      500U
#define DISCHARGE_TIMEOUT_MS     50U

static bsp_sw2_pos_t s_sw_stable = BSP_SW2_TRANSITION;
static bsp_sw2_pos_t s_sw_cand   = BSP_SW2_TRANSITION;
static uint8_t       s_sw_cnt    = 0;

static bsp_rail_t    s_auto_rail = BSP_RAIL_OFF;
static uint32_t      s_vport_mv  = 0;
static uint32_t      s_vtref_mv  = 0;

static bool          s_fault_vport = false;
static bool          s_fault_vtref = false;
static bool          s_fault_sense_invalid = false;
static bool          s_fault_manual_mismatch = false;

static bool          s_vtref_tracked = false;
static uint8_t       s_vtref_bad_cnt = 0;
static uint8_t       s_vport_bad_cnt = 0;
static uint8_t       s_manual_sense_div = 0;
static uint8_t       s_manual_mismatch_cnt = 0;
static uint8_t       s_manual_ok_cnt = 0;

static uint32_t      s_last_poll_ms = 0;

static bool rail_vport_in_window(bsp_rail_t rail, uint32_t mv)
{
    /* +-15% window around nominal rail voltage */
    switch (rail) {
        case BSP_RAIL_1V8: return (mv >= 1530U && mv <= 2070U);
        case BSP_RAIL_3V3: return (mv >= 2805U && mv <= 3795U);
        case BSP_RAIL_5V0: return (mv >= 4250U && mv <= 5750U);
        default:           return false;
    }
}

static app_sense_suggest_t classify_target_mv(uint32_t mv)
{
    if (mv < 1200U) {
        return SENSE_SUGGEST_NONE;
    }
    if (mv >= 1450U && mv <= 2200U) {
        return SENSE_SUGGEST_1V8;
    }
    if (mv >= 2600U && mv <= 3900U) {
        return SENSE_SUGGEST_3V3;
    }
    if (mv >= 4200U && mv <= 5600U) {
        return SENSE_SUGGEST_5V0;
    }
    return SENSE_SUGGEST_INVALID;
}

static bsp_rail_t suggest_to_rail(app_sense_suggest_t s)
{
    switch (s) {
        case SENSE_SUGGEST_1V8: return BSP_RAIL_1V8;
        case SENSE_SUGGEST_3V3: return BSP_RAIL_3V3;
        case SENSE_SUGGEST_5V0: return BSP_RAIL_5V0;
        default:                return BSP_RAIL_OFF;
    }
}

bsp_rail_t app_level_get_active_rail(void)
{
    switch (s_sw_stable) {
        case BSP_SW2_1V8:  return BSP_RAIL_1V8;
        case BSP_SW2_3V3:  return BSP_RAIL_3V3;
        case BSP_SW2_5V0:  return BSP_RAIL_5V0;
        case BSP_SW2_AUTO: return s_auto_rail;
        default:           return BSP_RAIL_OFF;
    }
}

static void discharge_vcc_port(void)
{
    bsp_oe_set(false);
    bsp_vcc_auto_sw_set(BSP_RAIL_OFF);
    s_auto_rail = BSP_RAIL_OFF;

    uint32_t start = bsp_millis();
    while ((uint32_t)(bsp_millis() - start) < DISCHARGE_TIMEOUT_MS) {
        s_vport_mv = bsp_adc_sense_read_mv_fast(SENSE_CH_VCC_PORT);
        if (s_vport_mv < DISCHARGE_THRESH_MV) {
            break;
        }
        bsp_delay_ms(1U);
    }
}

void app_level_init(void)
{
    bsp_oe_set(false);
    bsp_vcc_auto_sw_set(BSP_RAIL_OFF);
    s_auto_rail = BSP_RAIL_OFF;

    /* Initial SW2 read */
    s_sw_stable = bsp_sw2_read_raw();
    s_sw_cand   = s_sw_stable;
    s_sw_cnt    = 0;

    s_vport_mv = bsp_adc_sense_read_mv(SENSE_CH_VCC_PORT, false);
    s_vtref_mv = bsp_adc_sense_read_mv(SENSE_CH_VTREF, false);
    s_fault_vport = false;
    s_fault_vtref = false;
    s_fault_sense_invalid = false;
    s_fault_manual_mismatch = false;
    s_vtref_tracked = false;
    s_vtref_bad_cnt = 0;
    s_vport_bad_cnt = 0;
    s_manual_sense_div = 0;
    s_manual_mismatch_cnt = 0;
    s_manual_ok_cnt = 0;
    s_last_poll_ms = bsp_millis();
}

void app_level_poll(void)
{
    uint32_t now = bsp_millis();
    if ((uint32_t)(now - s_last_poll_ms) < SW2_POLL_PERIOD_MS) {
        return;
    }
    s_last_poll_ms = now;

    /* 1. SW2 scan & 20 ms debounce */
    bsp_sw2_pos_t raw = bsp_sw2_read_raw();
    if (raw == BSP_SW2_TRANSITION) {
        /* Immediate safety shutoff on switch transition */
        if (bsp_oe_get() || bsp_vcc_auto_sw_get() != BSP_RAIL_OFF) {
            bsp_oe_set(false);
            bsp_vcc_auto_sw_set(BSP_RAIL_OFF);
            s_auto_rail = BSP_RAIL_OFF;
        }
    }

    if (raw == s_sw_cand) {
        if (s_sw_cnt < SW2_DEBOUNCE_TICKS) {
            s_sw_cnt++;
            if (s_sw_cnt == SW2_DEBOUNCE_TICKS && s_sw_stable != raw) {
                s_sw_stable = raw;
                /* Any SW2 position change forces OE off and resets auto switches */
                bsp_oe_set(false);
                bsp_vcc_auto_sw_set(BSP_RAIL_OFF);
                s_auto_rail = BSP_RAIL_OFF;
                s_fault_vport = false;
                s_fault_vtref = false;
                s_fault_sense_invalid = false;
                s_fault_manual_mismatch = false;
                s_vtref_tracked = false;
                s_vtref_bad_cnt = 0;
                s_vport_bad_cnt = 0;
                s_manual_sense_div = 0;
                s_manual_mismatch_cnt = 0;
                s_manual_ok_cnt = 0;
            }
        }
    } else {
        s_sw_cand = raw;
        s_sw_cnt = 1U;
    }

    /* Manual position guarantees all TPS22917 switches remain OFF */
    if (s_sw_stable != BSP_SW2_AUTO && bsp_vcc_auto_sw_get() != BSP_RAIL_OFF) {
        bsp_vcc_auto_sw_set(BSP_RAIL_OFF);
        s_auto_rail = BSP_RAIL_OFF;
    }

    /* 2. Periodic VCC_PORT & VTref monitoring */
    s_vport_mv = bsp_adc_sense_read_mv_fast(SENSE_CH_VCC_PORT);
    s_vtref_mv = bsp_adc_sense_read_mv_fast(SENSE_CH_VTREF);

    bsp_rail_t rail = app_level_get_active_rail();
    if (rail != BSP_RAIL_OFF) {
        if (!rail_vport_in_window(rail, s_vport_mv)) {
            if (++s_vport_bad_cnt >= 4U) { /* 20 ms persistent out-of-window */
                if (bsp_oe_get()) {
                    bsp_oe_set(false);
                }
                s_fault_vport = true;
            }
        } else {
            s_vport_bad_cnt = 0;
            if (s_fault_vport && !bsp_oe_get()) {
                s_fault_vport = false;
            }
        }
    } else {
        s_vport_bad_cnt = 0;
        if (bsp_oe_get()) {
            bsp_oe_set(false);
        }
    }

    /* 3. VTref hot-plug / brownout guard when OE is ON */
    if (bsp_oe_get() && g_sys_cfg.vtref_guard_en) {
        if (!s_vtref_tracked && s_vtref_mv >= 1200U) {
            /* VTref became present while OE is on -> start tracking */
            s_vtref_tracked = true;
        }
        if (s_vtref_tracked) {
            bool drop = (s_vtref_mv < 1000U);
            app_sense_suggest_t vt_s = classify_target_mv(s_vtref_mv);
            bool mismatch = (suggest_to_rail(vt_s) != rail);

            if (drop || mismatch) {
                if (++s_vtref_bad_cnt >= VTREF_GUARD_TICKS) {
                    bsp_oe_set(false);
                    s_fault_vtref = true;
                    s_vtref_bad_cnt = 0;
                }
            } else {
                s_vtref_bad_cnt = 0;
            }
        }
    } else {
        s_vtref_bad_cnt = 0;
    }

    /* 4. Manual SW2 interface-level mismatch monitor (warns via fast RGB blink) */
    if (s_sw_stable == BSP_SW2_1V8 || s_sw_stable == BSP_SW2_3V3 || s_sw_stable == BSP_SW2_5V0) {
        if (++s_manual_sense_div >= MANUAL_SENSE_DIV_TICKS) {
            s_manual_sense_div = 0;
            bool mismatch = false;
            if (!bsp_oe_get()) {
                /* OE is OFF: safe to sense all target pins (VTref, SWDIO, UART_RX) */
                app_sense_result_t res;
                app_level_sense(SENSE_SRC_ALL, &res);
                if (res.suggested != SENSE_SUGGEST_NONE &&
                    suggest_to_rail(res.suggested) != rail) {
                    mismatch = true;
                }
            } else if (s_vtref_mv >= 1200U) {
                /* OE is ON: only VTref is independent of level-shifter drive */
                app_sense_suggest_t vt_s = classify_target_mv(s_vtref_mv);
                if (suggest_to_rail(vt_s) != rail) {
                    mismatch = true;
                }
            }

            if (mismatch) {
                s_manual_ok_cnt = 0;
                if (s_manual_mismatch_cnt < MANUAL_MISMATCH_SET_CNT) {
                    s_manual_mismatch_cnt++;
                }
                if (s_manual_mismatch_cnt >= MANUAL_MISMATCH_SET_CNT) {
                    s_fault_manual_mismatch = true;
                }
            } else {
                s_manual_mismatch_cnt = 0;
                if (s_manual_ok_cnt < MANUAL_MISMATCH_CLR_CNT) {
                    s_manual_ok_cnt++;
                }
                if (s_manual_ok_cnt >= MANUAL_MISMATCH_CLR_CNT) {
                    s_fault_manual_mismatch = false;
                }
            }
        }
    } else {
        s_fault_manual_mismatch = false;
        s_manual_sense_div = 0;
        s_manual_mismatch_cnt = 0;
        s_manual_ok_cnt = 0;
    }
}

app_level_err_t app_level_set_oe(bool enable)
{
    if (!enable) {
        bsp_oe_set(false);
        return LEVEL_OK;
    }

    if (s_sw_stable == BSP_SW2_TRANSITION) {
        bsp_oe_set(false);
        return LEVEL_ERR_SW_TRANSITION;
    }

    bsp_rail_t rail = app_level_get_active_rail();
    if (rail == BSP_RAIL_OFF) {
        bsp_oe_set(false);
        return LEVEL_ERR_NO_RAIL;
    }

    /* Fresh filtered read of VCC_PORT & VTref */
    s_vport_mv = bsp_adc_sense_read_mv(SENSE_CH_VCC_PORT, false);
    s_vtref_mv = bsp_adc_sense_read_mv(SENSE_CH_VTREF, false);

    if (!rail_vport_in_window(rail, s_vport_mv)) {
        bsp_oe_set(false);
        s_fault_vport = true;
        return LEVEL_ERR_VPORT_RANGE;
    }

    if (g_sys_cfg.vtref_guard_en && s_vtref_mv >= 1200U) {
        app_sense_suggest_t vt_s = classify_target_mv(s_vtref_mv);
        if (suggest_to_rail(vt_s) != rail) {
            bsp_oe_set(false);
            s_fault_vtref = true;
            return LEVEL_ERR_VTREF_FAULT;
        }
        s_vtref_tracked = true;
    } else {
        s_vtref_tracked = false;
    }

    s_fault_vport = false;
    s_fault_vtref = false;
    s_fault_sense_invalid = false;
    s_vtref_bad_cnt = 0;
    s_vport_bad_cnt = 0;

    bsp_oe_set(true);
    return LEVEL_OK;
}

app_level_err_t app_level_set_auto_rail(bsp_rail_t rail)
{
    if (s_sw_stable != BSP_SW2_AUTO) {
        return LEVEL_ERR_SW_NOT_AUTO;
    }

    s_fault_vport = false;
    s_fault_vtref = false;
    s_fault_sense_invalid = false;

    /* Break-Before-Make: OE off -> all switches off -> wait VCC_PORT < 0.5V */
    discharge_vcc_port();

    if (rail == BSP_RAIL_OFF) {
        s_vport_mv = bsp_adc_sense_read_mv(SENSE_CH_VCC_PORT, false);
        return LEVEL_OK;
    }

    /* Enable only the requested TPS22917 switch and wait 5 ms soft-start */
    bsp_vcc_auto_sw_set(rail);
    bsp_delay_ms(5U);

    s_vport_mv = bsp_adc_sense_read_mv(SENSE_CH_VCC_PORT, false);
    if (!rail_vport_in_window(rail, s_vport_mv)) {
        bsp_vcc_auto_sw_set(BSP_RAIL_OFF);
        s_auto_rail = BSP_RAIL_OFF;
        s_fault_vport = true;
        return LEVEL_ERR_VPORT_RANGE;
    }

    s_auto_rail = rail;
    return LEVEL_OK;
}

void app_level_sense(app_sense_src_t src, app_sense_result_t *out)
{
    if (!out) {
        return;
    }
    memset(out, 0, sizeof(*out));

    out->vport_mv   = bsp_adc_sense_read_mv(SENSE_CH_VCC_PORT, false);
    out->vtref_mv   = bsp_adc_sense_read_mv(SENSE_CH_VTREF,    false);
    out->swdio_mv   = bsp_adc_sense_read_mv(SENSE_CH_SWDIO,    true);
    out->uart_rx_mv = bsp_adc_sense_read_mv(SENSE_CH_UART_RX,  true);

    s_vport_mv = out->vport_mv;
    s_vtref_mv = out->vtref_mv;

    out->picked_src = "none";
    out->picked_mv  = 0U;

    if (src == SENSE_SRC_VTREF) {
        out->suggested  = classify_target_mv(out->vtref_mv);
        out->picked_src = "vtref";
        out->picked_mv  = out->vtref_mv;
        return;
    }
    if (src == SENSE_SRC_SWDIO) {
        out->suggested  = classify_target_mv(out->swdio_mv);
        out->picked_src = "swdio";
        out->picked_mv  = out->swdio_mv;
        return;
    }
    if (src == SENSE_SRC_RX) {
        out->suggested  = classify_target_mv(out->uart_rx_mv);
        out->picked_src = "rx";
        out->picked_mv  = out->uart_rx_mv;
        return;
    }

    /* SENSE_SRC_ALL: Priority 1 = VTref (>= 1.20 V) */
    if (out->vtref_mv >= 1200U) {
        out->suggested  = classify_target_mv(out->vtref_mv);
        out->picked_src = "vtref";
        out->picked_mv  = out->vtref_mv;
        return;
    }

    /* Priority 2 = SWDIO & UART_RX fallback */
    app_sense_suggest_t s_swdio = classify_target_mv(out->swdio_mv);
    app_sense_suggest_t s_rx    = classify_target_mv(out->uart_rx_mv);

    if (s_swdio == SENSE_SUGGEST_INVALID || s_rx == SENSE_SUGGEST_INVALID) {
        out->suggested  = SENSE_SUGGEST_INVALID;
        out->picked_src = (s_swdio == SENSE_SUGGEST_INVALID) ? "swdio" : "rx";
        out->picked_mv  = (s_swdio == SENSE_SUGGEST_INVALID) ? out->swdio_mv : out->uart_rx_mv;
        return;
    }

    if (s_swdio != SENSE_SUGGEST_NONE && s_rx != SENSE_SUGGEST_NONE) {
        if (s_swdio == s_rx) {
            out->suggested  = s_swdio;
            out->picked_src = "swdio+rx";
            out->picked_mv  = (out->swdio_mv + out->uart_rx_mv) / 2U;
        } else {
            out->suggested  = SENSE_SUGGEST_CONFLICT;
            out->picked_src = "conflict";
            out->picked_mv  = out->swdio_mv;
        }
    } else if (s_swdio != SENSE_SUGGEST_NONE) {
        out->suggested  = s_swdio;
        out->picked_src = "swdio";
        out->picked_mv  = out->swdio_mv;
    } else if (s_rx != SENSE_SUGGEST_NONE) {
        out->suggested  = s_rx;
        out->picked_src = "rx";
        out->picked_mv  = out->uart_rx_mv;
    } else {
        out->suggested  = SENSE_SUGGEST_NONE;
        out->picked_src = "none";
        out->picked_mv  = 0U;
    }
}

app_level_err_t app_level_auto(app_sense_src_t src, bool enable_oe, app_sense_result_t *out)
{
    if (s_sw_stable != BSP_SW2_AUTO) {
        return LEVEL_ERR_SW_NOT_AUTO;
    }

    s_fault_sense_invalid = false;
    s_fault_vtref = false;

    /* Ensure OE=1 and all TPS22917 OFF before sensing to prevent back-feeding */
    discharge_vcc_port();

    app_sense_result_t res;
    app_level_sense(src, &res);
    if (out) {
        *out = res;
    }

    if (res.suggested == SENSE_SUGGEST_NONE) {
        return LEVEL_ERR_NO_TARGET;
    }
    if (res.suggested == SENSE_SUGGEST_INVALID) {
        s_fault_sense_invalid = true;
        return LEVEL_ERR_INVALID_TARGET;
    }
    if (res.suggested == SENSE_SUGGEST_CONFLICT) {
        s_fault_sense_invalid = true;
        return LEVEL_ERR_CONFLICT_TARGET;
    }

    bsp_rail_t rail = suggest_to_rail(res.suggested);
    app_level_err_t err = app_level_set_auto_rail(rail);
    if (err != LEVEL_OK) {
        return err;
    }

    if (out) {
        out->vport_mv = s_vport_mv;
    }

    if (res.vtref_mv >= 1200U) {
        s_vtref_tracked = true;
    }

    if (enable_oe) {
        return app_level_set_oe(true);
    }
    return LEVEL_OK;
}

void app_level_set_vtref_guard(bool enable)
{
    g_sys_cfg.vtref_guard_en = enable ? 1U : 0U;
    if (!enable) {
        s_fault_vtref = false;
        s_vtref_bad_cnt = 0;
    }
}

bool app_level_get_vtref_guard(void)
{
    return (g_sys_cfg.vtref_guard_en != 0U);
}

bsp_sw2_pos_t app_level_get_sw_pos(void)       { return s_sw_stable; }
uint32_t      app_level_get_vport_mv(void)     { return s_vport_mv; }
uint32_t      app_level_get_vtref_mv(void)     { return s_vtref_mv; }
bool          app_level_get_oe(void)           { return bsp_oe_get(); }
bool          app_level_has_vport_fault(void)  { return s_fault_vport; }
bool          app_level_has_vtref_fault(void)  { return s_fault_vtref; }
bool          app_level_has_invalid_sense_fault(void) { return s_fault_sense_invalid; }
bool          app_level_has_manual_mismatch(void) { return s_fault_manual_mismatch; }

bool app_level_has_any_fault(void)
{
    return (s_fault_vport || s_fault_vtref || s_fault_sense_invalid || s_fault_manual_mismatch);
}

void app_level_clear_faults(void)
{
    s_fault_vport = false;
    s_fault_vtref = false;
    s_fault_sense_invalid = false;
    s_fault_manual_mismatch = false;
    s_vtref_bad_cnt = 0;
    s_vport_bad_cnt = 0;
    s_manual_mismatch_cnt = 0;
    s_manual_ok_cnt = 0;
}

const char *app_level_sw_str(bsp_sw2_pos_t pos)
{
    switch (pos) {
        case BSP_SW2_AUTO: return "auto";
        case BSP_SW2_1V8:  return "1v8";
        case BSP_SW2_3V3:  return "3v3";
        case BSP_SW2_5V0:  return "5v0";
        default:           return "transition";
    }
}

const char *app_level_rail_str(bsp_rail_t rail)
{
    switch (rail) {
        case BSP_RAIL_1V8: return "1v8";
        case BSP_RAIL_3V3: return "3v3";
        case BSP_RAIL_5V0: return "5v0";
        default:           return "off";
    }
}

const char *app_level_suggest_str(app_sense_suggest_t s)
{
    switch (s) {
        case SENSE_SUGGEST_1V8:      return "1v8";
        case SENSE_SUGGEST_3V3:      return "3v3";
        case SENSE_SUGGEST_5V0:      return "5v0";
        case SENSE_SUGGEST_INVALID:  return "invalid";
        case SENSE_SUGGEST_CONFLICT: return "conflict";
        default:                     return "none";
    }
}
