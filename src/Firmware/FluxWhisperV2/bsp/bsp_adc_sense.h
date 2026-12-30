#ifndef BSP_ADC_SENSE_H
#define BSP_ADC_SENSE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ADC3 channel indices */
enum {
    SENSE_CH_VCC_PORT = 0, /* PA0: ADC3_IN0, V = V_adc * 2.0 */
    SENSE_CH_SWDIO    = 1, /* PA1: ADC3_IN1, V = V_adc * 2.0 (500k high-Z) */
    SENSE_CH_UART_RX  = 2, /* PA2: ADC3_IN2, V = V_adc * 2.0 (500k high-Z) */
    SENSE_CH_VTREF    = 3  /* PA3: ADC3_IN3, V = V_adc * 15.1 / 5.1 */
};

void bsp_adc_sense_init(void);

/* Single blocking conversion with max sample time (640.5 cycles) */
uint16_t bsp_adc_sense_read_raw(uint8_t ch_idx);

/* Multi-sample filtered millivolt read (16 samples; percentile90 resists bus pulses) */
uint32_t bsp_adc_sense_read_mv(uint8_t ch_idx, bool percentile90);

/* Fast single/4-sample average read for tight polling (e.g., discharge wait) */
uint32_t bsp_adc_sense_read_mv_fast(uint8_t ch_idx);

#ifdef __cplusplus
}
#endif

#endif /* BSP_ADC_SENSE_H */
