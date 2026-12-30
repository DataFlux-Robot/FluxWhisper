#include "app_energy.h"
#include "at32f435_437.h"
#include <string.h>

typedef struct {
    uint64_t energy_uj;      /* sum of instantaneous power (mW * 1 ms = uJ) */
    uint64_t charge_uc;      /* sum of instantaneous current (mA * 1 ms = uC) */
    uint32_t i_peak_ma;
    uint32_t vout_min_mv;
    uint32_t elapsed_ms;
    bool     has_sample;
} energy_acc_t;

static volatile energy_acc_t s_acc[2];

void app_energy_init(void)
{
    app_energy_reset(0U);
}

void app_energy_1khz_isr(uint8_t ch_idx, bool is_on, int32_t vout_mv, int32_t i_ma)
{
    if (ch_idx >= 2U || !is_on) {
        return;
    }

    uint32_t v = (vout_mv > 0) ? (uint32_t)vout_mv : 0U;
    uint32_t i = (i_ma > 0) ? (uint32_t)i_ma : 0U;
    uint32_t p_mw = (uint32_t)(((uint64_t)v * (uint64_t)i) / 1000ULL);

    volatile energy_acc_t *a = &s_acc[ch_idx];
    a->energy_uj += (uint64_t)p_mw; /* 1 mW * 1 ms = 1 uJ */
    a->charge_uc += (uint64_t)i;    /* 1 mA * 1 ms = 1 uC */
    a->elapsed_ms++;

    if (i > a->i_peak_ma) {
        a->i_peak_ma = i;
    }
    if (!a->has_sample || v < a->vout_min_mv) {
        a->vout_min_mv = v;
        a->has_sample = true;
    }
}

void app_energy_reset(uint8_t ch)
{
    __disable_irq();
    if (ch == 0U || ch == 1U) {
        memset((void *)&s_acc[0], 0, sizeof(energy_acc_t));
    }
    if (ch == 0U || ch == 2U) {
        memset((void *)&s_acc[1], 0, sizeof(energy_acc_t));
    }
    __enable_irq();
}

void app_energy_get(uint8_t ch, app_energy_stats_t *out)
{
    if (!out || (ch != 1U && ch != 2U)) {
        return;
    }
    uint8_t idx = ch - 1U;
    energy_acc_t snap;

    __disable_irq();
    snap = s_acc[idx];
    __enable_irq();

    /* 1 mWh = 3.6 J = 3,600,000 uJ; 1 mAh = 3.6 C = 3,600,000 uC */
    out->energy_mwh  = (double)snap.energy_uj / 3600000.0;
    out->charge_mah  = (double)snap.charge_uc / 3600000.0;
    out->i_peak_ma   = snap.i_peak_ma;
    out->vout_min_mv = snap.has_sample ? snap.vout_min_mv : 0U;
    out->elapsed_ms  = snap.elapsed_ms;
}
