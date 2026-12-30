#include "app_power.h"
#include "app_energy.h"
#include "at32f435_437.h"
#include "bsp_clock.h"
#include "bsp_flash.h"
#include "bsp_gpio.h"
#include "bsp_uart.h"

#define VIN_LOW_THRESH_MV      3500
#define BACKPOWER_THRESH_MV    500
#define CYCLE_DROP_THRESH_MV   300
#define CYCLE_DROP_TIMEOUT_MS  5000U

typedef enum {
    CYCLE_IDLE = 0,
    CYCLE_WAIT_OFF_TIME,
    CYCLE_WAIT_DROP
} cycle_state_t;

typedef struct {
    volatile app_pwr_fault_t fault;
    volatile uint32_t        turn_on_ms;
    volatile uint32_t        turn_off_ms;
    volatile uint8_t         ocp_consec;
    volatile uint8_t         ovp_consec;
    cycle_state_t            cycle_state;
    uint32_t                 cycle_start_ms;
    uint32_t                 cycle_off_ms;
    bool                     cycle_wait_drop;
    bool                     cycle_force;
} pwr_ch_ctx_t;

static pwr_ch_ctx_t s_ch[2];

void app_power_init(void)
{
    for (int i = 0; i < 2; i++) {
        s_ch[i].fault = PWR_FAULT_NONE;
        s_ch[i].turn_on_ms = 0;
        s_ch[i].turn_off_ms = 0;
        s_ch[i].ocp_consec = 0;
        s_ch[i].ovp_consec = 0;
        s_ch[i].cycle_state = CYCLE_IDLE;
        s_ch[i].cycle_start_ms = 0;
        s_ch[i].cycle_off_ms = 0;
        s_ch[i].cycle_wait_drop = false;
        s_ch[i].cycle_force = false;
    }
    bsp_ext_en_set(1U, false);
    bsp_ext_en_set(2U, false);
}

static void check_ch_protection_isr(uint8_t idx, uint16_t raw_vout, uint16_t raw_i, bool *tripped)
{
    uint8_t ch = idx + 1U;
    if (!bsp_ext_en_get(ch) || s_ch[idx].fault != PWR_FAULT_NONE) {
        s_ch[idx].ocp_consec = 0;
        s_ch[idx].ovp_consec = 0;
        return;
    }

    uint32_t elapsed = (uint32_t)(bsp_millis() - s_ch[idx].turn_on_ms);
    if (elapsed < (uint32_t)g_sys_cfg.blank_ms[idx]) {
        s_ch[idx].ocp_consec = 0;
        s_ch[idx].ovp_consec = 0;
        return;
    }

    uint8_t v_cal = (idx == 0U) ? CAL_CH_VOUT1 : CAL_CH_VOUT2;
    uint8_t i_cal = (idx == 0U) ? CAL_CH_I1    : CAL_CH_I2;
    int32_t vout_mv = bsp_adc_raw_to_v_mv(v_cal, raw_vout);
    int32_t i_ma    = bsp_adc_raw_to_i_ma(i_cal, raw_i);

    if (i_ma > 0 && (uint32_t)i_ma > g_sys_cfg.ocp_ma[idx]) {
        s_ch[idx].ocp_consec++;
        if (s_ch[idx].ocp_consec >= 2U || (uint32_t)i_ma > (g_sys_cfg.ocp_ma[idx] + g_sys_cfg.ocp_ma[idx] / 5U)) {
            bsp_ext_en_set(ch, false);
            s_ch[idx].fault = PWR_FAULT_OCP;
            s_ch[idx].cycle_state = CYCLE_IDLE;
            if (tripped) *tripped = true;
            return;
        }
    } else {
        s_ch[idx].ocp_consec = 0;
    }

    if (vout_mv > 0 && (uint32_t)vout_mv > g_sys_cfg.ovp_mv[idx]) {
        s_ch[idx].ovp_consec++;
        if (s_ch[idx].ovp_consec >= 2U) {
            bsp_ext_en_set(ch, false);
            s_ch[idx].fault = PWR_FAULT_OVP;
            s_ch[idx].cycle_state = CYCLE_IDLE;
            if (tripped) *tripped = true;
            return;
        }
    } else {
        s_ch[idx].ovp_consec = 0;
    }
}

void app_power_1khz_isr(const bsp_power_raw_t *raw)
{
    if (!raw) {
        return;
    }

    /* Fast OCP/OVP check */
    check_ch_protection_isr(0U, raw->vout1, raw->i1, NULL);
    check_ch_protection_isr(1U, raw->vout2, raw->i2, NULL);

    /* Background energy/charge integration */
    if (bsp_ext_en_get(1U)) {
        int32_t v1 = bsp_adc_raw_to_v_mv(CAL_CH_VOUT1, raw->vout1);
        int32_t i1 = bsp_adc_raw_to_i_ma(CAL_CH_I1, raw->i1);
        app_energy_1khz_isr(0U, true, v1, i1);
    }
    if (bsp_ext_en_get(2U)) {
        int32_t v2 = bsp_adc_raw_to_v_mv(CAL_CH_VOUT2, raw->vout2);
        int32_t i2 = bsp_adc_raw_to_i_ma(CAL_CH_I2, raw->i2);
        app_energy_1khz_isr(1U, true, v2, i2);
    }
}

bool app_power_wave_check_isr(uint8_t ch_mask, uint32_t w0, uint32_t w1)
{
    bool tripped = false;
    bool use_ch1 = (ch_mask & 0x01U) != 0U;
    bool use_ch2 = (ch_mask & 0x02U) != 0U;

    if (use_ch1 && !use_ch2) {
        check_ch_protection_isr(0U, (uint16_t)(w0 & 0xFFFFU), (uint16_t)(w0 >> 16), &tripped);
    } else if (!use_ch1 && use_ch2) {
        check_ch_protection_isr(1U, (uint16_t)(w0 & 0xFFFFU), (uint16_t)(w0 >> 16), &tripped);
    } else if (use_ch1 && use_ch2) {
        check_ch_protection_isr(0U, (uint16_t)(w0 & 0xFFFFU), (uint16_t)(w0 >> 16), &tripped);
        check_ch_protection_isr(1U, (uint16_t)(w1 & 0xFFFFU), (uint16_t)(w1 >> 16), &tripped);
    }
    return tripped;
}

app_pwr_err_t app_power_set(uint8_t ch, bool on, bool force)
{
    if (ch != 1U && ch != 2U) {
        return PWR_ERR_INVALID_CH;
    }
    uint8_t idx = ch - 1U;

    /* Cancel any active power-cycle when explicitly commanded */
    s_ch[idx].cycle_state = CYCLE_IDLE;

    if (!on) {
        if (bsp_ext_en_get(ch)) {
            s_ch[idx].turn_off_ms = bsp_millis();
        }
        bsp_ext_en_set(ch, false);
        s_ch[idx].ocp_consec = 0;
        s_ch[idx].ovp_consec = 0;
        return PWR_OK;
    }

    if (s_ch[idx].fault != PWR_FAULT_NONE) {
        return PWR_ERR_FAULT_LATCHED;
    }

    if (!force) {
        app_pwr_meas_t m;
        app_power_get_meas(ch, &m);
        if (m.vin_mv < VIN_LOW_THRESH_MV) {
            return PWR_ERR_VIN_TOO_LOW;
        }
    }

    s_ch[idx].turn_on_ms = bsp_millis();
    s_ch[idx].ocp_consec = 0;
    s_ch[idx].ovp_consec = 0;
    bsp_ext_en_set(ch, true);
    return PWR_OK;
}

app_pwr_err_t app_power_cycle(uint8_t ch, uint32_t off_ms, bool wait_drop, bool force)
{
    if (ch != 1U && ch != 2U) {
        return PWR_ERR_INVALID_CH;
    }
    uint8_t idx = ch - 1U;

    if (s_ch[idx].fault != PWR_FAULT_NONE) {
        return PWR_ERR_FAULT_LATCHED;
    }
    if (!force) {
        app_pwr_meas_t m;
        app_power_get_meas(ch, &m);
        if (m.vin_mv < VIN_LOW_THRESH_MV) {
            return PWR_ERR_VIN_TOO_LOW;
        }
    }

    if (bsp_ext_en_get(ch)) {
        s_ch[idx].turn_off_ms = bsp_millis();
    }
    bsp_ext_en_set(ch, false);
    s_ch[idx].cycle_state = CYCLE_WAIT_OFF_TIME;
    s_ch[idx].cycle_start_ms = bsp_millis();
    s_ch[idx].cycle_off_ms = off_ms;
    s_ch[idx].cycle_wait_drop = wait_drop;
    s_ch[idx].cycle_force = force;
    return PWR_OK;
}

void app_power_force_all_off(void)
{
    s_ch[0].cycle_state = CYCLE_IDLE;
    s_ch[1].cycle_state = CYCLE_IDLE;
    bsp_ext_en_set(1U, false);
    bsp_ext_en_set(2U, false);
}

void app_power_poll(void)
{
    uint32_t now = bsp_millis();

    for (uint8_t idx = 0; idx < 2U; idx++) {
        uint8_t ch = idx + 1U;
        if (s_ch[idx].cycle_state == CYCLE_WAIT_OFF_TIME) {
            if ((uint32_t)(now - s_ch[idx].cycle_start_ms) >= s_ch[idx].cycle_off_ms) {
                if (s_ch[idx].cycle_wait_drop) {
                    s_ch[idx].cycle_state = CYCLE_WAIT_DROP;
                    s_ch[idx].cycle_start_ms = now;
                } else {
                    s_ch[idx].cycle_state = CYCLE_IDLE;
                    (void)app_power_set(ch, true, s_ch[idx].cycle_force);
                }
            }
        } else if (s_ch[idx].cycle_state == CYCLE_WAIT_DROP) {
            app_pwr_meas_t m;
            app_power_get_meas(ch, &m);
            if (m.vout_mv < CYCLE_DROP_THRESH_MV ||
                (uint32_t)(now - s_ch[idx].cycle_start_ms) >= CYCLE_DROP_TIMEOUT_MS) {
                s_ch[idx].cycle_state = CYCLE_IDLE;
                (void)app_power_set(ch, true, s_ch[idx].cycle_force);
            }
        }
    }

    /* Enforce D6 == EXT_EN2 invariant */
    bsp_led_d6_set(bsp_ext_en_get(2U));
}

bool app_power_set_prot(uint8_t ch, uint32_t ocp_ma, uint32_t ovp_mv, uint16_t blank_ms)
{
    if (ch != 1U && ch != 2U) {
        return false;
    }
    if (ocp_ma < 100U || ocp_ma > 13200U || ovp_mv < 1000U || ovp_mv > 68000U || blank_ms > 5000U) {
        return false;
    }
    uint8_t idx = ch - 1U;
    g_sys_cfg.ocp_ma[idx]   = ocp_ma;
    g_sys_cfg.ovp_mv[idx]   = ovp_mv;
    g_sys_cfg.blank_ms[idx] = blank_ms;
    return true;
}

void app_power_clear_fault(uint8_t ch)
{
    __disable_irq();
    if (ch == 0U || ch == 1U) {
        s_ch[0].fault = PWR_FAULT_NONE;
        s_ch[0].ocp_consec = 0;
        s_ch[0].ovp_consec = 0;
    }
    if (ch == 0U || ch == 2U) {
        s_ch[1].fault = PWR_FAULT_NONE;
        s_ch[1].ocp_consec = 0;
        s_ch[1].ovp_consec = 0;
    }
    __enable_irq();
}

void app_power_get_meas(uint8_t ch, app_pwr_meas_t *out)
{
    if (!out || (ch != 1U && ch != 2U)) {
        return;
    }
    uint8_t idx = ch - 1U;
    bsp_power_raw_t raw;
    bsp_adc_sync_get_avg_raw(&raw);

    out->enabled = bsp_ext_en_get(ch);
    if (ch == 1U) {
        out->vin_mv  = bsp_adc_raw_to_v_mv(CAL_CH_VIN1,  raw.vin1);
        out->vout_mv = bsp_adc_raw_to_v_mv(CAL_CH_VOUT1, raw.vout1);
        out->i_ma    = bsp_adc_raw_to_i_ma(CAL_CH_I1,    raw.i1);
    } else {
        out->vin_mv  = bsp_adc_raw_to_v_mv(CAL_CH_VIN2,  raw.vin2);
        out->vout_mv = bsp_adc_raw_to_v_mv(CAL_CH_VOUT2, raw.vout2);
        out->i_ma    = bsp_adc_raw_to_i_ma(CAL_CH_I2,    raw.i2);
    }

    uint32_t v = (out->vout_mv > 0) ? (uint32_t)out->vout_mv : 0U;
    uint32_t i = (out->i_ma > 0) ? (uint32_t)out->i_ma : 0U;
    out->p_mw      = (uint32_t)(((uint64_t)v * (uint64_t)i) / 1000ULL);
    /* Wait 50 ms after turn-off for 32-point average and output capacitance to settle */
    bool settled_off = (!out->enabled && ((uint32_t)(bsp_millis() - s_ch[idx].turn_off_ms) >= 50U));
    out->backpower = (settled_off && out->vout_mv > BACKPOWER_THRESH_MV);
    out->vin_low   = (out->vin_mv < VIN_LOW_THRESH_MV);
    out->fault     = s_ch[idx].fault;
    out->cycling   = (s_ch[idx].cycle_state != CYCLE_IDLE);
}

bool app_power_has_any_fault(void)
{
    return (s_ch[0].fault != PWR_FAULT_NONE || s_ch[1].fault != PWR_FAULT_NONE);
}

const char *app_power_fault_str(app_pwr_fault_t f)
{
    switch (f) {
        case PWR_FAULT_OCP: return "ocp";
        case PWR_FAULT_OVP: return "ovp";
        default:            return "none";
    }
}
