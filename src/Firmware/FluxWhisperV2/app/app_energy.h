#ifndef APP_ENERGY_H
#define APP_ENERGY_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    double   energy_mwh;
    double   charge_mah;
    uint32_t i_peak_ma;
    uint32_t vout_min_mv;
    uint32_t elapsed_ms;
} app_energy_stats_t;

void app_energy_init(void);
void app_energy_1khz_isr(uint8_t ch_idx, bool is_on, int32_t vout_mv, int32_t i_ma);
void app_energy_reset(uint8_t ch); /* ch = 1, 2, or 0 for both */
void app_energy_get(uint8_t ch, app_energy_stats_t *out);

#ifdef __cplusplus
}
#endif

#endif /* APP_ENERGY_H */
