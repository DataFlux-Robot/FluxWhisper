#ifndef APP_WAVE_H
#define APP_WAVE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WAVE_BUF_WORDS  114688U /* 448 KB / 4 bytes */

extern uint32_t g_wave_buf[WAVE_BUF_WORDS];

typedef enum {
    WAVE_STATE_IDLE = 0,
    WAVE_STATE_ARMED,      /* Pre-trigger ring fill */
    WAVE_STATE_CAPTURING,  /* Post-trigger fill */
    WAVE_STATE_DONE,       /* Capture complete, stats ready */
    WAVE_STATE_SENDING     /* Binary DMA frame upload in progress */
} app_wave_state_t;

typedef enum {
    WAVE_TRIG_MANUAL = 0,
    WAVE_TRIG_ON1    = 1,
    WAVE_TRIG_OFF1   = 2,
    WAVE_TRIG_ON2    = 3,
    WAVE_TRIG_OFF2   = 4
} app_wave_trig_t;

typedef struct {
    uint32_t vout_min_mv;
    uint32_t vout_max_mv;
    uint32_t vout_avg_mv;
    uint32_t i_peak_ma;
    uint32_t i_avg_ma;
    uint32_t p_peak_mw;
    uint64_t energy_uj;
    uint32_t rise_time_us;
} app_wave_stats_t;

typedef struct {
    app_wave_state_t state;
    uint8_t          ch_mask;
    uint32_t         rate_hz;
    uint32_t         samples;
    uint32_t         pre_samples;
    app_wave_trig_t  trig;
    bool             fault_during_cap;
    uint32_t         est_ms;
    uint32_t         bin_bytes;
} app_wave_info_t;

void app_wave_init(void);
void app_wave_poll(void);

/* Called from ADC wave ISR */
void app_wave_block_isr(uint32_t w0, uint32_t w1);

/* Start atomic capture */
bool app_wave_capture(uint8_t ch_mask,
                      uint32_t rate_hz,
                      uint32_t samples,
                      uint8_t pre_pct,
                      app_wave_trig_t trig,
                      const char **err_code,
                      const char **err_msg,
                      const char **err_hint);

void app_wave_abort(void);

void app_wave_get_info(app_wave_info_t *out);
bool app_wave_get_stats(app_wave_stats_t *out);
const char *app_wave_state_str(app_wave_state_t st);

/* Start wave.read JSON + binary upload; returns false if no completed capture */
bool app_wave_read_start(uint32_t *out_bin_bytes);
bool app_wave_is_sending(void);

/* Max sample groups for given ch_mask */
uint32_t app_wave_max_samples_for_mask(uint8_t ch_mask);

#ifdef __cplusplus
}
#endif

#endif /* APP_WAVE_H */
