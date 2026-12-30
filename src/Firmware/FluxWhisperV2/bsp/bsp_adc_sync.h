#ifndef BSP_ADC_SYNC_H
#define BSP_ADC_SYNC_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    ADC_SYNC_MODE_STOPPED = 0,
    ADC_SYNC_MODE_NORMAL  = 1,
    ADC_SYNC_MODE_WAVE    = 2
} bsp_adc_sync_mode_t;

typedef struct {
    uint16_t vout1;
    uint16_t i1;
    uint16_t vin1;
    uint16_t vout2;
    uint16_t i2;
    uint16_t vin2;
    uint16_t vrefint;
    uint16_t temp;
} bsp_power_raw_t;

/* Callback invoked at 1 kHz in normal mode ISR */
typedef void (*bsp_adc_normal_cb_t)(const bsp_power_raw_t *raw);

/* Callback invoked periodically in wave mode ISR with latest sample pair(s) */
typedef void (*bsp_adc_wave_block_cb_t)(uint32_t latest_word0, uint32_t latest_word1);

void bsp_adc_sync_init(void);
void bsp_adc_sync_register_callbacks(bsp_adc_normal_cb_t normal_cb,
                                     bsp_adc_wave_block_cb_t wave_cb);

/* Normal 1 kHz continuous background sampling mode */
void bsp_adc_sync_start_normal(void);

/* High-speed waveform capture mode:
 *   ch_mask: bit0=CH1, bit1=CH2, bit2=include VIN
 *   rate_hz: 1000..100000
 *   buf:     destination 32-bit buffer (g_wave_buf)
 *   req_samples: requested sample groups
 *   out_actual_rate_hz: actual TMR2 trigger frequency
 *   out_ring_samples: actual circular ring capacity in sample groups
 *   out_words_per_sample: uint32_t words per sample group (1, 2, or 3)
 */
bool bsp_adc_sync_start_wave(uint8_t ch_mask,
                             uint32_t rate_hz,
                             uint32_t *buf,
                             uint32_t buf_max_words,
                             uint32_t req_samples,
                             uint32_t *out_actual_rate_hz,
                             uint32_t *out_ring_samples,
                             uint8_t *out_words_per_sample);

void bsp_adc_sync_stop(void);
bsp_adc_sync_mode_t bsp_adc_sync_get_mode(void);

/* Tear-free wave DMA progress query */
void bsp_adc_sync_wave_progress(uint32_t *out_total_samples, uint32_t *out_wr_idx);

/* 32-point sliding average raw readings (from normal 1 kHz mode) */
void bsp_adc_sync_get_avg_raw(bsp_power_raw_t *out);

/* VREFINT-compensated VDDA in mV and internal MCU temperature in 0.1 deg C */
uint32_t bsp_adc_sync_get_vref_mv(void);
int32_t  bsp_adc_sync_get_mcu_temp_decidegc(void);

/* Physical unit conversion helpers (incorporating VREFINT & Flash calibration) */
float    bsp_adc_get_ina_zero_lsb(void);
int32_t  bsp_adc_raw_to_v_mv(uint8_t cal_idx, uint16_t raw);
int32_t  bsp_adc_raw_to_i_ma(uint8_t cal_idx, uint16_t raw);
uint32_t bsp_adc_get_v_scale_uv_lsb(uint8_t cal_idx);
uint32_t bsp_adc_get_i_scale_ua_lsb(uint8_t cal_idx);

#ifdef __cplusplus
}
#endif

#endif /* BSP_ADC_SYNC_H */
