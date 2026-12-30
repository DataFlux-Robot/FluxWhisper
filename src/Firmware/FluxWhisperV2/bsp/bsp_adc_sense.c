#include "bsp_adc_sense.h"
#include "bsp_adc_sync.h"
#include "at32f435_437.h"

static const adc_channel_select_type s_sense_channels[4] = {
    ADC_CHANNEL_0, /* PA0: VCC_PORT */
    ADC_CHANNEL_1, /* PA1: TDO_SWDIO_SENS */
    ADC_CHANNEL_2, /* PA2: UART_RX_SENS */
    ADC_CHANNEL_3  /* PA3: VTref */
};

void bsp_adc_sense_init(void)
{
    gpio_init_type gpio;
    adc_base_config_type adc_base;

    crm_periph_clock_enable(CRM_GPIOA_PERIPH_CLOCK, TRUE);
    crm_periph_clock_enable(CRM_ADC3_PERIPH_CLOCK, TRUE);

    /* PA0..PA3 analog inputs */
    gpio_default_para_init(&gpio);
    gpio.gpio_mode = GPIO_MODE_ANALOG;
    gpio.gpio_pull = GPIO_PULL_NONE;
    gpio.gpio_pins = GPIO_PINS_0 | GPIO_PINS_1 | GPIO_PINS_2 | GPIO_PINS_3;
    gpio_init(GPIOA, &gpio);

    adc_enable(ADC3, FALSE);

    adc_base_default_para_init(&adc_base);
    adc_base.sequence_mode = FALSE;
    adc_base.repeat_mode = FALSE;
    adc_base.data_align = ADC_RIGHT_ALIGNMENT;
    adc_base.ordinary_channel_length = 1;
    adc_base_config(ADC3, &adc_base);

    adc_resolution_set(ADC3, ADC_RESOLUTION_12B);
    adc_ordinary_conversion_trigger_set(ADC3, ADC_ORDINARY_TRIG_TMR1CH1, ADC_ORDINARY_TRIG_EDGE_NONE);

    adc_enable(ADC3, TRUE);
    while (adc_flag_get(ADC3, ADC_RDY_FLAG) == RESET) {
    }

    adc_calibration_init(ADC3);
    while (adc_calibration_init_status_get(ADC3)) {
    }
    adc_calibration_start(ADC3);
    while (adc_calibration_status_get(ADC3)) {
    }
}

uint16_t bsp_adc_sense_read_raw(uint8_t ch_idx)
{
    if (ch_idx >= 4U) {
        return 0U;
    }

    adc_ordinary_channel_set(ADC3, s_sense_channels[ch_idx], 1, ADC_SAMPLETIME_640_5);
    adc_flag_clear(ADC3, ADC_OCCE_FLAG);
    adc_ordinary_software_trigger_enable(ADC3, TRUE);

    uint32_t timeout = 200000U;
    while (adc_flag_get(ADC3, ADC_OCCE_FLAG) == RESET && timeout > 0U) {
        timeout--;
    }
    return adc_ordinary_conversion_data_get(ADC3);
}

static uint32_t raw_to_mv(uint8_t ch_idx, uint32_t raw)
{
    uint32_t vref_mv = bsp_adc_sync_get_vref_mv();
    /* V_adc_mv = raw * vref_mv / 4095 */
    if (ch_idx == SENSE_CH_VTREF) {
        /* V_tref = V_adc * (15.1 / 5.1) = V_adc * 151 / 51 */
        uint64_t num = (uint64_t)raw * (uint64_t)vref_mv * 151ULL;
        return (uint32_t)((num + (4095ULL * 51ULL / 2ULL)) / (4095ULL * 51ULL));
    }
    /* VCC_PORT, SWDIO, UART_RX: V = V_adc * 2.0 */
    uint64_t num = (uint64_t)raw * (uint64_t)vref_mv * 2ULL;
    return (uint32_t)((num + 2047ULL) / 4095ULL);
}

static void sort_u16(uint16_t *arr, uint32_t n)
{
    for (uint32_t i = 1U; i < n; i++) {
        uint16_t key = arr[i];
        int32_t j = (int32_t)i - 1;
        while (j >= 0 && arr[j] > key) {
            arr[j + 1] = arr[j];
            j--;
        }
        arr[j + 1] = key;
    }
}

uint32_t bsp_adc_sense_read_mv(uint8_t ch_idx, bool percentile90)
{
    if (ch_idx >= 4U) {
        return 0U;
    }

    /* Discard 2 dummy conversions so high-Z 500k source settles on S&H cap */
    (void)bsp_adc_sense_read_raw(ch_idx);
    (void)bsp_adc_sense_read_raw(ch_idx);

    uint16_t samples[16];
    for (uint32_t i = 0; i < 16U; i++) {
        samples[i] = bsp_adc_sense_read_raw(ch_idx);
    }

    sort_u16(samples, 16U);

    uint32_t raw_est;
    if (percentile90) {
        /* 90th percentile: average of index 13 and 14 (out of 0..15) */
        raw_est = ((uint32_t)samples[13] + (uint32_t)samples[14] + 1U) / 2U;
    } else {
        /* Trimmed mean: drop lowest 2 and highest 2, average middle 12 */
        uint32_t sum = 0;
        for (uint32_t i = 2U; i < 14U; i++) {
            sum += samples[i];
        }
        raw_est = (sum + 6U) / 12U;
    }

    return raw_to_mv(ch_idx, raw_est);
}

uint32_t bsp_adc_sense_read_mv_fast(uint8_t ch_idx)
{
    if (ch_idx >= 4U) {
        return 0U;
    }
    (void)bsp_adc_sense_read_raw(ch_idx);
    uint32_t sum = 0;
    for (uint32_t i = 0; i < 4U; i++) {
        sum += bsp_adc_sense_read_raw(ch_idx);
    }
    return raw_to_mv(ch_idx, (sum + 2U) / 4U);
}
