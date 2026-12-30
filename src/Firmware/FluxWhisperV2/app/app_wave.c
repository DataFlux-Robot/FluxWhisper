#include "app_wave.h"
#include "app_power.h"
#include "bsp_adc_sync.h"
#include "bsp_clock.h"
#include "bsp_flash.h"
#include "bsp_uart.h"
#include <stdio.h>
#include <string.h>

/* 448 KB static waveform buffer located in upper 512 KB SRAM (0x20010000..0x2007FFFF) */
uint32_t g_wave_buf[WAVE_BUF_WORDS] __attribute__((section(".wave_buf"), aligned(4)));

/* Binary frame header (28 bytes, packed little-endian) */
typedef struct __attribute__((packed)) {
    uint16_t magic;          /* 0x55AA */
    uint8_t  version;        /* 0x01 */
    uint8_t  ch_mask;        /* bit0=CH1, bit1=CH2, bit2=VIN */
    uint32_t sample_rate_hz;
    uint32_t sample_count;
    uint32_t trigger_index;
    uint16_t vref_mv;
    uint16_t flags;          /* bits0..2=trig, bit3=fault_during_cap */
    uint32_t v_scale_uv_lsb;
    uint32_t i_scale_ua_lsb;
} wave_bin_hdr_t;

_Static_assert(sizeof(wave_bin_hdr_t) == 28, "wave_bin_hdr_t must be 28 bytes");

typedef enum {
    TX_STAGE_IDLE = 0,
    TX_STAGE_JSON,
    TX_STAGE_HDR,
    TX_STAGE_SEG1,
    TX_STAGE_SEG2,
    TX_STAGE_PACKED,
    TX_STAGE_CRC,
    TX_STAGE_FINISH
} wave_tx_stage_t;

static app_wave_state_t s_state = WAVE_STATE_IDLE;
static uint8_t          s_ch_mask = 0x01U;
static uint8_t          s_wps = 1U;
static uint32_t         s_rate_hz = 10000U;
static uint32_t         s_req_samples = 0U;
static uint32_t         s_ring_samples = 0U;
static uint32_t         s_n_pre = 0U;
static uint32_t         s_n_post = 0U;
static app_wave_trig_t  s_trig = WAVE_TRIG_MANUAL;
static uint32_t         s_trig_total = 0U;
static uint32_t         s_trig_ring_idx = 0U;
static uint32_t         s_start_ring_idx = 0U;
static uint16_t         s_vref_mv = 3300U;
static uint32_t         s_v_scale_uv = 0U;
static uint32_t         s_i_scale_ua = 0U;
static volatile bool    s_fault_during_cap = false;
static uint32_t         s_last_prot_ms = 0U;
static uint32_t         s_est_ms = 0U;
static bool             s_stats_valid = false;
static app_wave_stats_t s_stats;

/* Binary upload state */
static wave_tx_stage_t  s_tx_stage = TX_STAGE_IDLE;
static char             s_tx_json_buf[128];
static wave_bin_hdr_t   s_tx_hdr;
static uint16_t         s_tx_crc = 0xFFFFU;
static uint8_t          s_tx_crc_bytes[2];
static uint32_t         s_tx_packed_sent = 0U;
static uint8_t          s_tx_pack_buf[3072]; /* 512 samples * 6 bytes */

static uint16_t crc16_ccitt_update(uint16_t crc, const uint8_t *data, uint32_t len)
{
    for (uint32_t i = 0; i < len; i++) {
        crc ^= (uint16_t)data[i] << 8;
        for (int b = 0; b < 8; b++) {
            if (crc & 0x8000U) {
                crc = (uint16_t)((crc << 1) ^ 0x1021U);
            } else {
                crc = (uint16_t)(crc << 1);
            }
        }
    }
    return crc;
}

static uint32_t bytes_per_sample_wire(uint8_t ch_mask)
{
    bool c1 = (ch_mask & 0x01U) != 0U;
    bool c2 = (ch_mask & 0x02U) != 0U;
    bool vin = (ch_mask & 0x04U) != 0U;

    if (c1 && c2) {
        return vin ? 12U : 8U;
    }
    return vin ? 6U : 4U;
}

uint32_t app_wave_max_samples_for_mask(uint8_t ch_mask)
{
    bool c1 = (ch_mask & 0x01U) != 0U;
    bool c2 = (ch_mask & 0x02U) != 0U;
    bool vin = (ch_mask & 0x04U) != 0U;

    if (c1 && c2) {
        if (vin) {
            /* wps=3, double-buffer chunk=512 samples -> max 74 * 512 = 37888 */
            return (WAVE_BUF_WORDS / (3U * 512U)) * 512U;
        }
        /* wps=2 -> 57344 exact */
        return WAVE_BUF_WORDS / 2U;
    }
    if (vin) {
        return WAVE_BUF_WORDS / 2U;
    }
    return WAVE_BUF_WORDS; /* 114688 exact */
}

void app_wave_init(void)
{
    s_state = WAVE_STATE_IDLE;
    s_tx_stage = TX_STAGE_IDLE;
    s_stats_valid = false;
    s_fault_during_cap = false;
}

void app_wave_block_isr(uint32_t w0, uint32_t w1)
{
    if (s_state == WAVE_STATE_ARMED || s_state == WAVE_STATE_CAPTURING) {
        if (app_power_wave_check_isr(s_ch_mask, w0, w1)) {
            s_fault_during_cap = true;
        }
    }
}

static void execute_trigger_action(app_wave_trig_t trig)
{
    switch (trig) {
        case WAVE_TRIG_ON1:  (void)app_power_set(1U, true,  true); break;
        case WAVE_TRIG_OFF1: (void)app_power_set(1U, false, true); break;
        case WAVE_TRIG_ON2:  (void)app_power_set(2U, true,  true); break;
        case WAVE_TRIG_OFF2: (void)app_power_set(2U, false, true); break;
        case WAVE_TRIG_MANUAL:
        default:
            break;
    }
}

static uint16_t apply_lsb_offset(uint16_t raw, int16_t off)
{
    int32_t v = (int32_t)raw - (int32_t)off;
    if (v < 0) v = 0;
    if (v > 4095) v = 4095;
    return (uint16_t)v;
}

static uint16_t apply_current_cal(uint16_t raw, uint8_t ch_idx)
{
    uint8_t cal_idx = (ch_idx == 0U) ? CAL_CH_I1 : CAL_CH_I2;
    if (g_sys_cfg.ina_ref1_mv > 0U) {
        /* Subtract biased midpoint (V_REF1/2) + fine offset trim, clamped to >= 0 */
        int32_t zero_lsb = (int32_t)(bsp_adc_get_ina_zero_lsb() + 0.5f);
        int32_t v = (int32_t)raw - zero_lsb - (int32_t)g_sys_cfg.cal_offset_lsb[cal_idx];
        if (v < 0) v = 0;
        if (v > 4095) v = 4095;
        return (uint16_t)v;
    }
    uint16_t floor = g_sys_cfg.i_floor_lsb[ch_idx];
    if (floor > 0U && raw <= floor) {
        return 0U;
    }
    return apply_lsb_offset(raw, g_sys_cfg.cal_offset_lsb[cal_idx]);
}

static void apply_wave_offset_correction(void)
{
    if (s_req_samples == 0U || s_ring_samples == 0U) {
        return;
    }

    bool use_ch1 = (s_ch_mask & 0x01U) != 0U;
    bool use_ch2 = (s_ch_mask & 0x02U) != 0U;
    bool use_vin = (s_ch_mask & 0x04U) != 0U;

    uint32_t idx = s_start_ring_idx;
    for (uint32_t k = 0; k < s_req_samples; k++) {
        uint32_t base = idx * (uint32_t)s_wps;
        if (use_ch1 && !use_ch2) {
            uint32_t w0 = g_wave_buf[base];
            uint16_t v1 = apply_lsb_offset((uint16_t)(w0 & 0xFFFFU), g_sys_cfg.cal_offset_lsb[CAL_CH_VOUT1]);
            uint16_t i1 = apply_current_cal((uint16_t)(w0 >> 16), 0U);
            g_wave_buf[base] = (uint32_t)v1 | ((uint32_t)i1 << 16);
            if (use_vin) {
                uint32_t w1 = g_wave_buf[base + 1U];
                uint16_t vin1 = apply_lsb_offset((uint16_t)(w1 & 0xFFFFU), g_sys_cfg.cal_offset_lsb[CAL_CH_VIN1]);
                g_wave_buf[base + 1U] = (uint32_t)vin1 | (w1 & 0xFFFF0000U);
            }
        } else if (!use_ch1 && use_ch2) {
            uint32_t w0 = g_wave_buf[base];
            uint16_t v2 = apply_lsb_offset((uint16_t)(w0 & 0xFFFFU), g_sys_cfg.cal_offset_lsb[CAL_CH_VOUT2]);
            uint16_t i2 = apply_current_cal((uint16_t)(w0 >> 16), 1U);
            g_wave_buf[base] = (uint32_t)v2 | ((uint32_t)i2 << 16);
            if (use_vin) {
                uint32_t w1 = g_wave_buf[base + 1U];
                uint16_t vin2 = apply_lsb_offset((uint16_t)(w1 & 0xFFFFU), g_sys_cfg.cal_offset_lsb[CAL_CH_VIN2]);
                g_wave_buf[base + 1U] = (uint32_t)vin2 | (w1 & 0xFFFF0000U);
            }
        } else {
            uint32_t w0 = g_wave_buf[base];
            uint16_t v1 = apply_lsb_offset((uint16_t)(w0 & 0xFFFFU), g_sys_cfg.cal_offset_lsb[CAL_CH_VOUT1]);
            uint16_t i1 = apply_current_cal((uint16_t)(w0 >> 16), 0U);
            g_wave_buf[base] = (uint32_t)v1 | ((uint32_t)i1 << 16);

            uint32_t w1 = g_wave_buf[base + 1U];
            uint16_t v2 = apply_lsb_offset((uint16_t)(w1 & 0xFFFFU), g_sys_cfg.cal_offset_lsb[CAL_CH_VOUT2]);
            uint16_t i2 = apply_current_cal((uint16_t)(w1 >> 16), 1U);
            g_wave_buf[base + 1U] = (uint32_t)v2 | ((uint32_t)i2 << 16);

            if (use_vin) {
                uint32_t w2 = g_wave_buf[base + 2U];
                uint16_t vin1 = apply_lsb_offset((uint16_t)(w2 & 0xFFFFU), g_sys_cfg.cal_offset_lsb[CAL_CH_VIN1]);
                uint16_t vin2 = apply_lsb_offset((uint16_t)(w2 >> 16),     g_sys_cfg.cal_offset_lsb[CAL_CH_VIN2]);
                g_wave_buf[base + 2U] = (uint32_t)vin1 | ((uint32_t)vin2 << 16);
            }
        }
        if (++idx >= s_ring_samples) {
            idx = 0U;
        }
    }
}

static void compute_wave_stats(void)
{
    memset(&s_stats, 0, sizeof(s_stats));
    if (s_req_samples == 0U || s_ring_samples == 0U) {
        s_stats_valid = false;
        return;
    }

    uint32_t v_min = 0xFFFFFFFFU;
    uint32_t v_max = 0U;
    uint64_t v_sum = 0ULL;
    uint32_t i_peak = 0U;
    uint64_t i_sum = 0ULL;
    uint32_t p_peak = 0U;
    uint64_t p_sum_mw = 0ULL;

    /* Pass 1: min/max/avg/peak/energy (buffer samples are already offset-calibrated) */
    uint32_t idx = s_start_ring_idx;
    for (uint32_t k = 0; k < s_req_samples; k++) {
        uint32_t w0 = g_wave_buf[idx * s_wps];
        uint16_t raw_v = (uint16_t)(w0 & 0xFFFFU);
        uint16_t raw_i = (uint16_t)(w0 >> 16);

        uint32_t v_mv = (uint32_t)(((uint64_t)raw_v * (uint64_t)s_v_scale_uv + 500ULL) / 1000ULL);
        uint32_t i_ma = (uint32_t)(((uint64_t)raw_i * (uint64_t)s_i_scale_ua + 500ULL) / 1000ULL);
        uint32_t p_mw = (uint32_t)(((uint64_t)v_mv * (uint64_t)i_ma) / 1000ULL);

        if (v_mv < v_min) v_min = v_mv;
        if (v_mv > v_max) v_max = v_mv;
        v_sum += v_mv;
        if (i_ma > i_peak) i_peak = i_ma;
        i_sum += i_ma;
        if (p_mw > p_peak) p_peak = p_mw;
        p_sum_mw += p_mw;

        if (++idx >= s_ring_samples) {
            idx = 0U;
        }
    }

    s_stats.vout_min_mv = (v_min == 0xFFFFFFFFU) ? 0U : v_min;
    s_stats.vout_max_mv = v_max;
    s_stats.vout_avg_mv = (uint32_t)(v_sum / s_req_samples);
    s_stats.i_peak_ma   = i_peak;
    s_stats.i_avg_ma    = (uint32_t)(i_sum / s_req_samples);
    s_stats.p_peak_mw   = p_peak;
    /* energy_uj = sum(p_mw) * (1e6 us / rate_hz) / 1000 = sum(p_mw) * 1000 / rate_hz */
    s_stats.energy_uj   = (p_sum_mw * 1000ULL) / (uint64_t)s_rate_hz;

    /* Pass 2: 10% -> 90% rise time after trigger point */
    s_stats.rise_time_us = 0U;
    if (v_max > s_stats.vout_min_mv + 100U && s_n_pre < s_req_samples) {
        uint32_t span = v_max - s_stats.vout_min_mv;
        uint32_t th10 = s_stats.vout_min_mv + (span / 10U);
        uint32_t th90 = s_stats.vout_min_mv + ((span * 9U) / 10U);
        int32_t k10 = -1;
        int32_t k90 = -1;

        idx = (s_start_ring_idx + s_n_pre) % s_ring_samples;
        for (uint32_t k = s_n_pre; k < s_req_samples; k++) {
            uint32_t w0 = g_wave_buf[idx * s_wps];
            uint16_t raw_v = (uint16_t)(w0 & 0xFFFFU);
            uint32_t v_mv = (uint32_t)(((uint64_t)raw_v * (uint64_t)s_v_scale_uv + 500ULL) / 1000ULL);

            if (k10 < 0 && v_mv >= th10) {
                k10 = (int32_t)k;
            }
            if (k10 >= 0 && v_mv >= th90) {
                k90 = (int32_t)k;
                break;
            }
            if (++idx >= s_ring_samples) {
                idx = 0U;
            }
        }
        if (k10 >= 0 && k90 >= k10) {
            uint64_t dk = (uint64_t)(k90 - k10);
            s_stats.rise_time_us = (uint32_t)((dk * 1000000ULL) / (uint64_t)s_rate_hz);
        }
    }

    s_stats_valid = true;
}

bool app_wave_capture(uint8_t ch_mask,
                      uint32_t rate_hz,
                      uint32_t samples,
                      uint8_t pre_pct,
                      app_wave_trig_t trig,
                      const char **err_code,
                      const char **err_msg,
                      const char **err_hint)
{
    if (s_state == WAVE_STATE_SENDING) {
        if (err_code) *err_code = "WAVE_BUSY";
        if (err_msg)  *err_msg  = "Binary waveform upload in progress";
        if (err_hint) *err_hint = "Wait for wave.read upload to complete";
        return false;
    }

    if ((ch_mask & 0x03U) == 0U) {
        if (err_code) *err_code = "INVALID_PARAM";
        if (err_msg)  *err_msg  = "Invalid channel selection";
        if (err_hint) *err_hint = "Use ch=1, ch=2, or ch=both";
        return false;
    }

    if (rate_hz < 1000U || rate_hz > 100000U) {
        if (err_code) *err_code = "INVALID_PARAM";
        if (err_msg)  *err_msg  = "Sample rate out of range";
        if (err_hint) *err_hint = "Set rate between 1000 and 100000 Hz";
        return false;
    }

    uint32_t max_samp = app_wave_max_samples_for_mask(ch_mask);
    if (samples < 16U || samples > max_samp) {
        if (err_code) *err_code = "INVALID_PARAM";
        if (err_msg)  *err_msg  = "Sample count out of range for selected channels";
        if (err_hint) *err_hint = "Reduce samples (max 114688 single-ch, 57344 dual-ch)";
        return false;
    }

    if (pre_pct > 90U) {
        if (err_code) *err_code = "INVALID_PARAM";
        if (err_msg)  *err_msg  = "Pre-trigger percentage out of range";
        if (err_hint) *err_hint = "Set pre between 0 and 90";
        return false;
    }

    /* Snapshot VREF & calibration scales before stopping normal ADC mode */
    bool use_ch1 = (ch_mask & 0x01U) != 0U;
    s_vref_mv   = (uint16_t)bsp_adc_sync_get_vref_mv();
    s_v_scale_uv = bsp_adc_get_v_scale_uv_lsb(use_ch1 ? CAL_CH_VOUT1 : CAL_CH_VOUT2);
    s_i_scale_ua = bsp_adc_get_i_scale_ua_lsb(use_ch1 ? CAL_CH_I1    : CAL_CH_I2);

    uint32_t actual_rate = rate_hz;
    uint32_t ring_samples = 0;
    uint8_t  wps = 1;

    if (!bsp_adc_sync_start_wave(ch_mask, rate_hz, g_wave_buf, WAVE_BUF_WORDS,
                                 samples, &actual_rate, &ring_samples, &wps)) {
        bsp_adc_sync_start_normal();
        if (err_code) *err_code = "WAVE_START_FAIL";
        if (err_msg)  *err_msg  = "Failed to configure ADC/EDMA for waveform capture";
        if (err_hint) *err_hint = "Check samples/rate parameters and retry";
        return false;
    }

    s_ch_mask          = ch_mask;
    s_wps              = wps;
    s_rate_hz          = actual_rate;
    s_req_samples      = samples;
    s_ring_samples     = ring_samples;
    s_n_pre            = (uint32_t)(((uint64_t)samples * (uint64_t)pre_pct) / 100ULL);
    if (s_n_pre >= samples) {
        s_n_pre = samples - 1U;
    }
    s_n_post           = samples - s_n_pre;
    s_trig             = trig;
    s_trig_total       = 0U;
    s_trig_ring_idx    = 0U;
    s_start_ring_idx   = 0U;
    s_fault_during_cap = false;
    s_stats_valid      = false;
    s_est_ms           = (uint32_t)(((uint64_t)samples * 1000ULL + actual_rate - 1ULL) / actual_rate);
    s_state            = WAVE_STATE_ARMED;

    return true;
}

void app_wave_abort(void)
{
    if (s_state == WAVE_STATE_ARMED || s_state == WAVE_STATE_CAPTURING) {
        bsp_adc_sync_stop();
        bsp_adc_sync_start_normal();
    }
    s_state = WAVE_STATE_IDLE;
    s_tx_stage = TX_STAGE_IDLE;
    s_stats_valid = false;
}

static bool wave_needs_packing(void)
{
    bool c1 = (s_ch_mask & 0x01U) != 0U;
    bool c2 = (s_ch_mask & 0x02U) != 0U;
    bool vin = (s_ch_mask & 0x04U) != 0U;
    return (vin && !(c1 && c2));
}

bool app_wave_read_start(uint32_t *out_bin_bytes)
{
    if (s_state != WAVE_STATE_DONE || s_req_samples == 0U) {
        return false;
    }
    if (bsp_uart7_tx_busy()) {
        return false;
    }

    uint32_t payload_len = s_req_samples * bytes_per_sample_wire(s_ch_mask);
    uint32_t bin_bytes   = (uint32_t)sizeof(wave_bin_hdr_t) + payload_len + 2U;

    s_tx_hdr.magic          = 0x55AAU;
    s_tx_hdr.version        = 0x01U;
    s_tx_hdr.ch_mask        = s_ch_mask;
    s_tx_hdr.sample_rate_hz = s_rate_hz;
    s_tx_hdr.sample_count   = s_req_samples;
    s_tx_hdr.trigger_index  = s_n_pre;
    s_tx_hdr.vref_mv        = s_vref_mv;
    s_tx_hdr.flags          = (uint16_t)(((uint16_t)s_trig & 0x07U) | (s_fault_during_cap ? 0x08U : 0U));
    s_tx_hdr.v_scale_uv_lsb = s_v_scale_uv;
    s_tx_hdr.i_scale_ua_lsb = s_i_scale_ua;

    int n = snprintf(s_tx_json_buf, sizeof(s_tx_json_buf),
                     "{\"ok\":true,\"cmd\":\"wave.read\",\"data\":{\"bin_bytes\":%lu}}\n",
                     (unsigned long)bin_bytes);

    s_tx_crc = 0xFFFFU;
    s_tx_packed_sent = 0U;
    s_state = WAVE_STATE_SENDING;
    s_tx_stage = TX_STAGE_JSON;

    if (out_bin_bytes) {
        *out_bin_bytes = bin_bytes;
    }

    bsp_uart7_tx_dma_start((const uint8_t *)s_tx_json_buf, (uint32_t)n, NULL);
    return true;
}

static void wave_tx_poll(void)
{
    if (s_state != WAVE_STATE_SENDING || bsp_uart7_tx_busy()) {
        return;
    }

    switch (s_tx_stage) {
        case TX_STAGE_JSON:
            /* JSON line finished; send 28-byte binary header */
            s_tx_crc = crc16_ccitt_update(0xFFFFU, (const uint8_t *)&s_tx_hdr, sizeof(s_tx_hdr));
            s_tx_stage = TX_STAGE_HDR;
            bsp_uart7_tx_dma_start((const uint8_t *)&s_tx_hdr, sizeof(s_tx_hdr), NULL);
            break;

        case TX_STAGE_HDR:
            if (wave_needs_packing()) {
                s_tx_packed_sent = 0U;
                s_tx_stage = TX_STAGE_PACKED;
            } else {
                /* Zero-copy 2-segment unwrapped DMA send */
                uint32_t seg1_samples = s_ring_samples - s_start_ring_idx;
                if (seg1_samples > s_req_samples) {
                    seg1_samples = s_req_samples;
                }
                const uint8_t *p1 = (const uint8_t *)&g_wave_buf[s_start_ring_idx * s_wps];
                uint32_t len1 = seg1_samples * (uint32_t)s_wps * 4U;

                s_tx_crc = crc16_ccitt_update(s_tx_crc, p1, len1);
                s_tx_stage = (seg1_samples < s_req_samples) ? TX_STAGE_SEG1 : TX_STAGE_SEG2;
                bsp_uart7_tx_dma_start(p1, len1, NULL);
            }
            break;

        case TX_STAGE_SEG1: {
            uint32_t seg1_samples = s_ring_samples - s_start_ring_idx;
            uint32_t seg2_samples = s_req_samples - seg1_samples;
            const uint8_t *p2 = (const uint8_t *)&g_wave_buf[0];
            uint32_t len2 = seg2_samples * (uint32_t)s_wps * 4U;

            s_tx_crc = crc16_ccitt_update(s_tx_crc, p2, len2);
            s_tx_stage = TX_STAGE_SEG2;
            bsp_uart7_tx_dma_start(p2, len2, NULL);
            break;
        }

        case TX_STAGE_PACKED: {
            /* Pack [vout, isens, vin] (6 B/sample) in 512-sample chunks */
            if (s_tx_packed_sent >= s_req_samples) {
                s_tx_stage = TX_STAGE_SEG2;
                break;
            }
            uint32_t rem = s_req_samples - s_tx_packed_sent;
            uint32_t batch = (rem > 512U) ? 512U : rem;
            uint32_t ring_idx = (s_start_ring_idx + s_tx_packed_sent) % s_ring_samples;
            uint16_t *dst = (uint16_t *)s_tx_pack_buf;

            for (uint32_t i = 0; i < batch; i++) {
                uint32_t w0 = g_wave_buf[ring_idx * 2U];
                uint32_t w1 = g_wave_buf[ring_idx * 2U + 1U];
                *dst++ = (uint16_t)(w0 & 0xFFFFU); /* vout */
                *dst++ = (uint16_t)(w0 >> 16);     /* isens */
                *dst++ = (uint16_t)(w1 & 0xFFFFU); /* vin */
                if (++ring_idx >= s_ring_samples) {
                    ring_idx = 0U;
                }
            }
            s_tx_packed_sent += batch;
            uint32_t bytes = batch * 6U;
            s_tx_crc = crc16_ccitt_update(s_tx_crc, s_tx_pack_buf, bytes);
            if (s_tx_packed_sent >= s_req_samples) {
                s_tx_stage = TX_STAGE_SEG2;
            }
            bsp_uart7_tx_dma_start(s_tx_pack_buf, bytes, NULL);
            break;
        }

        case TX_STAGE_SEG2:
            /* Send 2-byte little-endian CRC16-CCITT */
            s_tx_crc_bytes[0] = (uint8_t)(s_tx_crc & 0xFFU);
            s_tx_crc_bytes[1] = (uint8_t)(s_tx_crc >> 8);
            s_tx_stage = TX_STAGE_CRC;
            bsp_uart7_tx_dma_start(s_tx_crc_bytes, 2U, NULL);
            break;

        case TX_STAGE_CRC:
            /* All binary bytes finished; restore DONE state */
            s_tx_stage = TX_STAGE_IDLE;
            s_state = WAVE_STATE_DONE;
            break;

        default:
            s_tx_stage = TX_STAGE_IDLE;
            s_state = WAVE_STATE_DONE;
            break;
    }
}

void app_wave_poll(void)
{
    if (s_state == WAVE_STATE_SENDING) {
        wave_tx_poll();
        return;
    }

    if (s_state == WAVE_STATE_ARMED) {
        uint32_t total = 0, wr_idx = 0;
        bsp_adc_sync_wave_progress(&total, &wr_idx);

        if (total >= s_n_pre) {
            s_trig_total    = total;
            s_trig_ring_idx = wr_idx;
            execute_trigger_action(s_trig);
            s_state = WAVE_STATE_CAPTURING;
        }
    }

    if (s_state == WAVE_STATE_CAPTURING) {
        uint32_t total = 0, wr_idx = 0;
        bsp_adc_sync_wave_progress(&total, &wr_idx);

        /* 1 ms real-time OCP/OVP check during capture regardless of DMA ring size */
        uint32_t now_ms = bsp_millis();
        if (now_ms != s_last_prot_ms && total > 0U) {
            s_last_prot_ms = now_ms;
            uint32_t last_idx = (wr_idx == 0U) ? (s_ring_samples - 1U) : (wr_idx - 1U);
            uint32_t w0 = g_wave_buf[last_idx * s_wps];
            uint32_t w1 = (s_wps >= 2U) ? g_wave_buf[last_idx * s_wps + 1U] : 0U;
            if (app_power_wave_check_isr(s_ch_mask, w0, w1)) {
                s_fault_during_cap = true;
            }
        }

        if ((uint32_t)(total - s_trig_total) >= s_n_post) {
            /* Freeze ADC/EDMA immediately so buffer does not overwrite start_idx */
            bsp_adc_sync_stop();

            /* Re-read exact start index from trigger index & N_pre */
            s_start_ring_idx = (s_trig_ring_idx + s_ring_samples - s_n_pre) % s_ring_samples;

            /* Restore normal 1 kHz background monitoring */
            bsp_adc_sync_start_normal();

            /* Apply zero-offset calibration in-place so wave.stats and wave.read align */
            apply_wave_offset_correction();

            /* Compute on-chip summary statistics for Agent */
            compute_wave_stats();
            s_state = WAVE_STATE_DONE;
        }
    }
}

void app_wave_get_info(app_wave_info_t *out)
{
    if (!out) {
        return;
    }
    out->state            = s_state;
    out->ch_mask          = s_ch_mask;
    out->rate_hz          = s_rate_hz;
    out->samples          = s_req_samples;
    out->pre_samples      = s_n_pre;
    out->trig             = s_trig;
    out->fault_during_cap = s_fault_during_cap;
    out->est_ms           = s_est_ms;
    out->bin_bytes        = (s_req_samples > 0U)
                            ? ((uint32_t)sizeof(wave_bin_hdr_t) + s_req_samples * bytes_per_sample_wire(s_ch_mask) + 2U)
                            : 0U;
}

bool app_wave_get_stats(app_wave_stats_t *out)
{
    if (!out || !s_stats_valid) {
        return false;
    }
    *out = s_stats;
    return true;
}

bool app_wave_is_sending(void)
{
    return (s_state == WAVE_STATE_SENDING);
}

const char *app_wave_state_str(app_wave_state_t st)
{
    switch (st) {
        case WAVE_STATE_ARMED:     return "armed";
        case WAVE_STATE_CAPTURING: return "capturing";
        case WAVE_STATE_DONE:      return "done";
        case WAVE_STATE_SENDING:   return "sending";
        default:                   return "idle";
    }
}
