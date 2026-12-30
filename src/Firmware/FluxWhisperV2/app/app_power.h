#ifndef APP_POWER_H
#define APP_POWER_H

#include "bsp_adc_sync.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    PWR_FAULT_NONE = 0,
    PWR_FAULT_OCP  = 1,
    PWR_FAULT_OVP  = 2
} app_pwr_fault_t;

typedef struct {
    bool            enabled;
    int32_t         vin_mv;
    int32_t         vout_mv;
    int32_t         i_ma;
    uint32_t        p_mw;
    bool            backpower;
    bool            vin_low;
    app_pwr_fault_t fault;
    bool            cycling;
} app_pwr_meas_t;

typedef enum {
    PWR_OK = 0,
    PWR_ERR_INVALID_CH,
    PWR_ERR_FAULT_LATCHED,
    PWR_ERR_VIN_TOO_LOW,
    PWR_ERR_BUSY_CYCLING
} app_pwr_err_t;

void app_power_init(void);
void app_power_poll(void);

/* Called from 1 kHz normal ADC ISR */
void app_power_1khz_isr(const bsp_power_raw_t *raw);

/* Called from wave capture ISR for OCP/OVP check; returns true if fault tripped */
bool app_power_wave_check_isr(uint8_t ch_mask, uint32_t w0, uint32_t w1);

/* Command APIs */
app_pwr_err_t app_power_set(uint8_t ch, bool on, bool force);
app_pwr_err_t app_power_cycle(uint8_t ch, uint32_t off_ms, bool wait_drop, bool force);
void          app_power_force_all_off(void);

bool app_power_set_prot(uint8_t ch, uint32_t ocp_ma, uint32_t ovp_mv, uint16_t blank_ms);
void app_power_clear_fault(uint8_t ch); /* 1, 2, or 0 for both */

void app_power_get_meas(uint8_t ch, app_pwr_meas_t *out);
bool app_power_has_any_fault(void);
const char *app_power_fault_str(app_pwr_fault_t f);

#ifdef __cplusplus
}
#endif

#endif /* APP_POWER_H */
