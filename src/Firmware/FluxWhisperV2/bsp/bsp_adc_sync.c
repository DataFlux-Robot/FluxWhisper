#include "bsp_adc_sync.h"
#include "bsp_flash.h"
#include "at32f435_437.h"
#include <string.h>

/* Normal mode: 5 simultaneous ADC1+ADC2 conversions per 1 kHz TMR2 trigger:
 *   word[0]: ADC1=IN5(VOUT1),   ADC2=IN4(ISENS1)
 *   word[1]: ADC1=IN8(VOUT2),   ADC2=IN7(ISENS2)
 *   word[2]: ADC1=IN6(VIN1),    ADC2=IN9(VIN2)
 *   word[3]: ADC1=IN17(VREFINT),ADC2=IN9(dummy)
 *   word[4]: ADC1=IN16(TEMP),   ADC2=IN9(dummy)
 */
#define NORMAL_FRAME_WORDS 5U
#define AVG_WINDOW_SIZE    32U
#define TMR2_CLK_HZ        288000000UL

static volatile bsp_adc_sync_mode_t s_mode = ADC_SYNC_MODE_STOPPED;
static bsp_adc_normal_cb_t s_normal_cb = NULL;
static bsp_adc_wave_block_cb_t s_wave_cb = NULL;

static volatile uint32_t s_normal_dma_buf[NORMAL_FRAME_WORDS];

/* 32-point sliding average ring */
static uint16_t s_avg_ring[8][AVG_WINDOW_SIZE];
static uint32_t s_avg_sum[8];
static uint8_t  s_avg_idx = 0;
static uint8_t  s_avg_count = 0;

/* Cached VREFINT / TEMP */
static volatile uint32_t s_vref_mv = 3300U;
static volatile int32_t  s_mcu_temp_dc = 250;

/* Wave capture EDMA state */
static uint32_t *s_wave_buf = NULL;
static uint8_t   s_wave_wps = 1U;
static uint32_t  s_wave_ring_samples = 0U;
static bool      s_wave_double_buf = false;
static uint32_t  s_wave_chunk_samples = 0U;
static uint32_t  s_wave_chunk_words = 0U;
static uint32_t  s_wave_num_blocks = 0U;
static volatile uint32_t s_wave_blocks_done = 0U;
static volatile uint32_t s_wave_cur_block = 0U;
static volatile uint32_t s_wave_next_block = 0U;
static volatile uint32_t s_wave_single_wraps = 0U;

static void tmr2_stop(void)
{
    tmr_counter_enable(TMR2, FALSE);
    tmr_counter_value_set(TMR2, 0);
}

static uint32_t tmr2_config_rate(uint32_t rate_hz)
{
    if (rate_hz < 100U) rate_hz = 100U;
    if (rate_hz > 100000U) rate_hz = 100000U;

    /* TMR2 is 32-bit timer clocked at 288 MHz (APB1=144MHz, APB1DIV=2 -> 2x) */
    uint32_t period_ticks = (TMR2_CLK_HZ + (rate_hz / 2U)) / rate_hz;
    if (period_ticks < 2U) period_ticks = 2U;

    tmr_reset(TMR2);
    tmr_32_bit_function_enable(TMR2, TRUE);
    tmr_base_init(TMR2, period_ticks - 1U, 0U);
    tmr_cnt_dir_set(TMR2, TMR_COUNT_UP);
    tmr_clock_source_div_set(TMR2, TMR_CLOCK_DIV1);
    tmr_period_buffer_enable(TMR2, TRUE);
    tmr_primary_mode_select(TMR2, TMR_PRIMARY_SEL_OVERFLOW);

    return (TMR2_CLK_HZ + (period_ticks / 2U)) / period_ticks;
}

static void edma_stream1_stop(void)
{
    edma_interrupt_enable(EDMA_STREAM1, EDMA_FDT_INT | EDMA_HDT_INT | EDMA_DTERR_INT, FALSE);
    edma_stream_enable(EDMA_STREAM1, FALSE);
    uint32_t timeout = 100000U;
    while (edma_stream_status_get(EDMA_STREAM1) != RESET && timeout > 0U) {
        timeout--;
    }
    edma_flag_clear(EDMA_FDT1_FLAG | EDMA_HDT1_FLAG | EDMA_DTERR1_FLAG | EDMA_DMERR1_FLAG | EDMA_FERR1_FLAG);
}

static void adc12_common_config(bool enable_dma)
{
    adc_common_config_type adc_com;
    adc_common_default_para_init(&adc_com);
    adc_com.combine_mode = ADC_ORDINARY_SMLT_ONLY_ONESLAVE_MODE;
    adc_com.div = ADC_HCLK_DIV_6; /* 288 MHz / 6 = 48 MHz ADCCLK */
    adc_com.common_dma_mode = enable_dma ? ADC_COMMON_DMAMODE_2 : ADC_COMMON_DMAMODE_DISABLE;
    adc_com.common_dma_request_repeat_state = enable_dma ? TRUE : FALSE;
    adc_com.sampling_interval = ADC_SAMPLING_INTERVAL_5CYCLES;
    adc_com.tempervintrv_state = TRUE;
    adc_com.vbat_state = FALSE;
    adc_common_config(&adc_com);
}

void bsp_adc_sync_init(void)
{
    gpio_init_type gpio;

    crm_periph_clock_enable(CRM_GPIOA_PERIPH_CLOCK, TRUE);
    crm_periph_clock_enable(CRM_GPIOB_PERIPH_CLOCK, TRUE);
    crm_periph_clock_enable(CRM_ADC1_PERIPH_CLOCK, TRUE);
    crm_periph_clock_enable(CRM_ADC2_PERIPH_CLOCK, TRUE);
    crm_periph_clock_enable(CRM_TMR2_PERIPH_CLOCK, TRUE);
    crm_periph_clock_enable(CRM_EDMA_PERIPH_CLOCK, TRUE);

    /* PA4..PA7 and PB0..PB1 analog inputs */
    gpio_default_para_init(&gpio);
    gpio.gpio_mode = GPIO_MODE_ANALOG;
    gpio.gpio_pull = GPIO_PULL_NONE;
    gpio.gpio_pins = GPIO_PINS_4 | GPIO_PINS_5 | GPIO_PINS_6 | GPIO_PINS_7;
    gpio_init(GPIOA, &gpio);

    gpio.gpio_pins = GPIO_PINS_0 | GPIO_PINS_1;
    gpio_init(GPIOB, &gpio);

    memset(s_avg_ring, 0, sizeof(s_avg_ring));
    memset(s_avg_sum, 0, sizeof(s_avg_sum));
    s_avg_idx = 0;
    s_avg_count = 0;

    adc_enable(ADC1, FALSE);
    adc_enable(ADC2, FALSE);

    adc12_common_config(false);

    /* Power on & calibrate ADC1 and ADC2 */
    adc_resolution_set(ADC1, ADC_RESOLUTION_12B);
    adc_resolution_set(ADC2, ADC_RESOLUTION_12B);

    adc_enable(ADC1, TRUE);
    while (adc_flag_get(ADC1, ADC_RDY_FLAG) == RESET) {
    }
    adc_calibration_init(ADC1);
    while (adc_calibration_init_status_get(ADC1)) {
    }
    adc_calibration_start(ADC1);
    while (adc_calibration_status_get(ADC1)) {
    }

    adc_enable(ADC2, TRUE);
    while (adc_flag_get(ADC2, ADC_RDY_FLAG) == RESET) {
    }
    adc_calibration_init(ADC2);
    while (adc_calibration_init_status_get(ADC2)) {
    }
    adc_calibration_start(ADC2);
    while (adc_calibration_status_get(ADC2)) {
    }

    edmamux_enable(TRUE);
    nvic_irq_enable(EDMA_Stream1_IRQn, 1, 0);

    s_mode = ADC_SYNC_MODE_STOPPED;
}

void bsp_adc_sync_register_callbacks(bsp_adc_normal_cb_t normal_cb,
                                     bsp_adc_wave_block_cb_t wave_cb)
{
    s_normal_cb = normal_cb;
    s_wave_cb = wave_cb;
}

void bsp_adc_sync_stop(void)
{
    tmr2_stop();
    adc_enable(ADC1, FALSE);
    adc_enable(ADC2, FALSE);
    edma_stream1_stop();
    adc12_common_config(false);
    s_mode = ADC_SYNC_MODE_STOPPED;
}

void bsp_adc_sync_start_normal(void)
{
    bsp_adc_sync_stop();

    /* Configure ADC1 & ADC2 5-step simultaneous sequence */
    adc_base_config_type base;
    adc_base_default_para_init(&base);
    base.sequence_mode = TRUE;
    base.repeat_mode = FALSE;
    base.data_align = ADC_RIGHT_ALIGNMENT;
    base.ordinary_channel_length = NORMAL_FRAME_WORDS;

    adc_base_config(ADC1, &base);
    adc_base_config(ADC2, &base);

    /* Step 1: CH1 VOUT1 + ISENS1 */
    adc_ordinary_channel_set(ADC1, ADC_CHANNEL_5,  1, ADC_SAMPLETIME_92_5);
    adc_ordinary_channel_set(ADC2, ADC_CHANNEL_4,  1, ADC_SAMPLETIME_92_5);
    /* Step 2: CH2 VOUT2 + ISENS2 */
    adc_ordinary_channel_set(ADC1, ADC_CHANNEL_8,  2, ADC_SAMPLETIME_92_5);
    adc_ordinary_channel_set(ADC2, ADC_CHANNEL_7,  2, ADC_SAMPLETIME_92_5);
    /* Step 3: VIN1 + VIN2 */
    adc_ordinary_channel_set(ADC1, ADC_CHANNEL_6,  3, ADC_SAMPLETIME_92_5);
    adc_ordinary_channel_set(ADC2, ADC_CHANNEL_9,  3, ADC_SAMPLETIME_92_5);
    /* Step 4: VREFINT (ADC1_IN17) + dummy */
    adc_ordinary_channel_set(ADC1, ADC_CHANNEL_17, 4, ADC_SAMPLETIME_247_5);
    adc_ordinary_channel_set(ADC2, ADC_CHANNEL_9,  4, ADC_SAMPLETIME_247_5);
    /* Step 5: MCU TEMP (ADC1_IN16) + dummy */
    adc_ordinary_channel_set(ADC1, ADC_CHANNEL_16, 5, ADC_SAMPLETIME_247_5);
    adc_ordinary_channel_set(ADC2, ADC_CHANNEL_9,  5, ADC_SAMPLETIME_247_5);

    adc_ordinary_conversion_trigger_set(ADC1, ADC_ORDINARY_TRIG_TMR2TRGOUT, ADC_ORDINARY_TRIG_EDGE_RISING);
    adc_ordinary_conversion_trigger_set(ADC2, ADC_ORDINARY_TRIG_TMR2TRGOUT, ADC_ORDINARY_TRIG_EDGE_NONE);

    /* Configure EDMA Stream 1 circular for 5 words */
    edma_reset(EDMA_STREAM1);
    edma_init_type edma;
    edma_default_para_init(&edma);
    edma.direction             = EDMA_DIR_PERIPHERAL_TO_MEMORY;
    edma.peripheral_base_addr  = (uint32_t)&ADCCOM->codt;
    edma.memory0_base_addr     = (uint32_t)s_normal_dma_buf;
    edma.buffer_size           = NORMAL_FRAME_WORDS;
    edma.peripheral_inc_enable = FALSE;
    edma.memory_inc_enable     = TRUE;
    edma.peripheral_data_width = EDMA_PERIPHERAL_DATA_WIDTH_WORD;
    edma.memory_data_width     = EDMA_MEMORY_DATA_WIDTH_WORD;
    edma.loop_mode_enable      = TRUE;
    edma.priority              = EDMA_PRIORITY_HIGH;
    edma.fifo_mode_enable      = FALSE;
    edma_init(EDMA_STREAM1, &edma);
    edmamux_init(EDMAMUX_CHANNEL1, EDMAMUX_DMAREQ_ID_ADC1);

    edma_flag_clear(EDMA_FDT1_FLAG | EDMA_HDT1_FLAG | EDMA_DTERR1_FLAG | EDMA_DMERR1_FLAG | EDMA_FERR1_FLAG);
    edma_interrupt_enable(EDMA_STREAM1, EDMA_FDT_INT, TRUE);

    s_mode = ADC_SYNC_MODE_NORMAL;

    adc12_common_config(true);
    edma_stream_enable(EDMA_STREAM1, TRUE);

    adc_enable(ADC2, TRUE);
    while (adc_flag_get(ADC2, ADC_RDY_FLAG) == RESET) {
    }
    adc_enable(ADC1, TRUE);
    while (adc_flag_get(ADC1, ADC_RDY_FLAG) == RESET) {
    }

    (void)tmr2_config_rate(1000U);
    tmr_counter_enable(TMR2, TRUE);
}

bool bsp_adc_sync_start_wave(uint8_t ch_mask,
                             uint32_t rate_hz,
                             uint32_t *buf,
                             uint32_t buf_max_words,
                             uint32_t req_samples,
                             uint32_t *out_actual_rate_hz,
                             uint32_t *out_ring_samples,
                             uint8_t *out_words_per_sample)
{
    if (!buf || req_samples == 0U || rate_hz < 1000U || rate_hz > 100000U) {
        return false;
    }

    bool use_ch1 = (ch_mask & 0x01U) != 0U;
    bool use_ch2 = (ch_mask & 0x02U) != 0U;
    bool use_vin = (ch_mask & 0x04U) != 0U;

    if (!use_ch1 && !use_ch2) {
        return false;
    }

    uint8_t wps = 0;
    if (use_ch1 && use_ch2) {
        wps = use_vin ? 3U : 2U;
    } else {
        wps = use_vin ? 2U : 1U;
    }

    uint32_t max_samples = buf_max_words / wps;
    if (req_samples > max_samples) {
        return false;
    }

    bsp_adc_sync_stop();

    /* Sample time selection: 47.5 cycles at 48 MHz = 1.25 us/step (3 steps = 3.75 us < 10 us @ 100 kSPS) */
    adc_sampletime_select_type stime = (rate_hz > 50000U) ? ADC_SAMPLETIME_24_5 : ADC_SAMPLETIME_47_5;

    adc_base_config_type base;
    adc_base_default_para_init(&base);
    base.sequence_mode = (wps > 1U) ? TRUE : FALSE;
    base.repeat_mode = FALSE;
    base.data_align = ADC_RIGHT_ALIGNMENT;
    base.ordinary_channel_length = wps;

    adc_base_config(ADC1, &base);
    adc_base_config(ADC2, &base);

    if (use_ch1 && !use_ch2) {
        adc_ordinary_channel_set(ADC1, ADC_CHANNEL_5, 1, stime); /* VOUT1 */
        adc_ordinary_channel_set(ADC2, ADC_CHANNEL_4, 1, stime); /* ISENS1 */
        if (use_vin) {
            adc_ordinary_channel_set(ADC1, ADC_CHANNEL_6, 2, stime); /* VIN1 */
            adc_ordinary_channel_set(ADC2, ADC_CHANNEL_4, 2, stime); /* dummy */
        }
    } else if (!use_ch1 && use_ch2) {
        adc_ordinary_channel_set(ADC1, ADC_CHANNEL_8, 1, stime); /* VOUT2 */
        adc_ordinary_channel_set(ADC2, ADC_CHANNEL_7, 1, stime); /* ISENS2 */
        if (use_vin) {
            adc_ordinary_channel_set(ADC1, ADC_CHANNEL_9, 2, stime); /* VIN2 */
            adc_ordinary_channel_set(ADC2, ADC_CHANNEL_7, 2, stime); /* dummy */
        }
    } else {
        adc_ordinary_channel_set(ADC1, ADC_CHANNEL_5, 1, stime); /* VOUT1 */
        adc_ordinary_channel_set(ADC2, ADC_CHANNEL_4, 1, stime); /* ISENS1 */
        adc_ordinary_channel_set(ADC1, ADC_CHANNEL_8, 2, stime); /* VOUT2 */
        adc_ordinary_channel_set(ADC2, ADC_CHANNEL_7, 2, stime); /* ISENS2 */
        if (use_vin) {
            adc_ordinary_channel_set(ADC1, ADC_CHANNEL_6, 3, stime); /* VIN1 */
            adc_ordinary_channel_set(ADC2, ADC_CHANNEL_9, 3, stime); /* VIN2 */
        }
    }

    adc_ordinary_conversion_trigger_set(ADC1, ADC_ORDINARY_TRIG_TMR2TRGOUT, ADC_ORDINARY_TRIG_EDGE_RISING);
    adc_ordinary_conversion_trigger_set(ADC2, ADC_ORDINARY_TRIG_TMR2TRGOUT, ADC_ORDINARY_TRIG_EDGE_NONE);

    s_wave_buf = buf;
    s_wave_wps = wps;
    s_wave_blocks_done = 0U;
    s_wave_cur_block = 0U;
    s_wave_next_block = 0U;
    s_wave_single_wraps = 0U;

    uint32_t total_req_words = req_samples * (uint32_t)wps;

    edma_reset(EDMA_STREAM1);
    edma_init_type edma;
    edma_default_para_init(&edma);
    edma.direction             = EDMA_DIR_PERIPHERAL_TO_MEMORY;
    edma.peripheral_base_addr  = (uint32_t)&ADCCOM->codt;
    edma.memory0_base_addr     = (uint32_t)buf;
    edma.peripheral_inc_enable = FALSE;
    edma.memory_inc_enable     = TRUE;
    edma.peripheral_data_width = EDMA_PERIPHERAL_DATA_WIDTH_WORD;
    edma.memory_data_width     = EDMA_MEMORY_DATA_WIDTH_WORD;
    edma.loop_mode_enable      = TRUE;
    edma.priority              = EDMA_PRIORITY_VERY_HIGH;
    edma.fifo_mode_enable      = FALSE;

    if (total_req_words <= 65532U) {
        /* Single circular ring fits within 16-bit EDMA counter */
        s_wave_double_buf = false;
        s_wave_ring_samples = req_samples;
        s_wave_chunk_samples = req_samples;
        s_wave_chunk_words = total_req_words;
        s_wave_num_blocks = 1U;

        edma.buffer_size = (uint16_t)total_req_words;
        edma_init(EDMA_STREAM1, &edma);
        edmamux_init(EDMAMUX_CHANNEL1, EDMAMUX_DMAREQ_ID_ADC1);
        edma_flag_clear(EDMA_FDT1_FLAG | EDMA_HDT1_FLAG | EDMA_DTERR1_FLAG | EDMA_DMERR1_FLAG | EDMA_FERR1_FLAG);
        edma_interrupt_enable(EDMA_STREAM1, EDMA_FDT_INT, TRUE);
    } else {
        /* Double-buffered circular ring across up to 448 KB (114,688 words) */
        const uint32_t chunk_samples = 512U;
        uint32_t chunk_words = chunk_samples * (uint32_t)wps;
        uint32_t max_blocks = buf_max_words / chunk_words;
        uint32_t req_blocks = (req_samples + chunk_samples - 1U) / chunk_samples;
        if (req_blocks < 2U) req_blocks = 2U;
        if (req_blocks > max_blocks) {
            return false;
        }

        s_wave_double_buf = true;
        s_wave_chunk_samples = chunk_samples;
        s_wave_chunk_words = chunk_words;
        s_wave_num_blocks = req_blocks;
        s_wave_ring_samples = req_blocks * chunk_samples;
        s_wave_cur_block = 0U;
        s_wave_next_block = (2U % req_blocks);

        edma.buffer_size = (uint16_t)chunk_words;
        edma_init(EDMA_STREAM1, &edma);
        edma_double_buffer_mode_init(EDMA_STREAM1, (uint32_t)(buf + chunk_words), EDMA_MEMORY_0);
        edma_double_buffer_mode_enable(EDMA_STREAM1, TRUE);
        edmamux_init(EDMAMUX_CHANNEL1, EDMAMUX_DMAREQ_ID_ADC1);
        edma_flag_clear(EDMA_FDT1_FLAG | EDMA_HDT1_FLAG | EDMA_DTERR1_FLAG | EDMA_DMERR1_FLAG | EDMA_FERR1_FLAG);
        edma_interrupt_enable(EDMA_STREAM1, EDMA_FDT_INT, TRUE);
    }

    s_mode = ADC_SYNC_MODE_WAVE;

    adc12_common_config(true);
    edma_stream_enable(EDMA_STREAM1, TRUE);

    adc_enable(ADC2, TRUE);
    while (adc_flag_get(ADC2, ADC_RDY_FLAG) == RESET) {
    }
    adc_enable(ADC1, TRUE);
    while (adc_flag_get(ADC1, ADC_RDY_FLAG) == RESET) {
    }

    uint32_t actual_rate = tmr2_config_rate(rate_hz);
    tmr_counter_enable(TMR2, TRUE);

    if (out_actual_rate_hz) *out_actual_rate_hz = actual_rate;
    if (out_ring_samples)   *out_ring_samples   = s_wave_ring_samples;
    if (out_words_per_sample) *out_words_per_sample = wps;
    return true;
}

bsp_adc_sync_mode_t bsp_adc_sync_get_mode(void)
{
    return s_mode;
}

void bsp_adc_sync_wave_progress(uint32_t *out_total_samples, uint32_t *out_wr_idx)
{
    if (!s_wave_double_buf) {
        uint32_t w1, w2, rem;
        do {
            w1  = s_wave_single_wraps;
            rem = (uint32_t)edma_data_number_get(EDMA_STREAM1);
            w2  = s_wave_single_wraps;
        } while (w1 != w2);

        uint32_t done_words = (rem <= s_wave_chunk_words) ? (s_wave_chunk_words - rem) : 0U;
        uint32_t done_samples = done_words / s_wave_wps;
        if (done_samples >= s_wave_ring_samples) {
            done_samples = 0U;
        }
        if (out_wr_idx)        *out_wr_idx        = done_samples;
        if (out_total_samples) *out_total_samples = w1 * s_wave_ring_samples + done_samples;
    } else {
        uint32_t b1, b2, cur_blk, rem;
        do {
            b1      = s_wave_blocks_done;
            cur_blk = s_wave_cur_block;
            rem     = (uint32_t)edma_data_number_get(EDMA_STREAM1);
            b2      = s_wave_blocks_done;
        } while (b1 != b2);

        uint32_t done_words = (rem <= s_wave_chunk_words) ? (s_wave_chunk_words - rem) : 0U;
        uint32_t done_in_blk = done_words / s_wave_wps;
        if (done_in_blk >= s_wave_chunk_samples) {
            done_in_blk = s_wave_chunk_samples - 1U;
        }
        uint32_t wr_idx = (cur_blk * s_wave_chunk_samples + done_in_blk) % s_wave_ring_samples;
        if (out_wr_idx)        *out_wr_idx        = wr_idx;
        if (out_total_samples) *out_total_samples = b1 * s_wave_chunk_samples + done_in_blk;
    }
}

void bsp_adc_sync_get_avg_raw(bsp_power_raw_t *out)
{
    if (!out) {
        return;
    }
    __disable_irq();
    uint8_t cnt = s_avg_count;
    uint32_t sums[8];
    for (int i = 0; i < 8; i++) {
        sums[i] = s_avg_sum[i];
    }
    __enable_irq();

    if (cnt == 0U) {
        memset(out, 0, sizeof(*out));
        return;
    }
    uint32_t half = cnt / 2U;
    out->vout1   = (uint16_t)((sums[0] + half) / cnt);
    out->i1      = (uint16_t)((sums[1] + half) / cnt);
    out->vin1    = (uint16_t)((sums[2] + half) / cnt);
    out->vout2   = (uint16_t)((sums[3] + half) / cnt);
    out->i2      = (uint16_t)((sums[4] + half) / cnt);
    out->vin2    = (uint16_t)((sums[5] + half) / cnt);
    out->vrefint = (uint16_t)((sums[6] + half) / cnt);
    out->temp    = (uint16_t)((sums[7] + half) / cnt);
}

uint32_t bsp_adc_sync_get_vref_mv(void)
{
    return s_vref_mv;
}

int32_t bsp_adc_sync_get_mcu_temp_decidegc(void)
{
    return s_mcu_temp_dc;
}

int32_t bsp_adc_raw_to_v_mv(uint8_t cal_idx, uint16_t raw)
{
    if (cal_idx >= CAL_CH_COUNT) {
        return 0;
    }
    float adj = (float)((int32_t)raw - (int32_t)g_sys_cfg.cal_offset_lsb[cal_idx]);
    if (adj < 0.0f) {
        adj = 0.0f;
    }
    /* V_mv = adj * (vref_mv / 4095.0) * (10510.0 / 510.0) * gain */
    float mv = adj * ((float)s_vref_mv / 4095.0f) * (10510.0f / 510.0f) * g_sys_cfg.cal_gain[cal_idx];
    return (int32_t)(mv + 0.5f);
}

float bsp_adc_get_ina_zero_lsb(void)
{
    if (g_sys_cfg.ina_ref1_mv == 0U || s_vref_mv == 0U) {
        return 0.0f;
    }
    /* INA241A3 midpoint: V_zero = (V_REF1 + V_REF2) / 2, with REF2 = GND */
    float v_zero_mv = 0.5f * (float)g_sys_cfg.ina_ref1_mv;
    return (v_zero_mv * 4095.0f) / (float)s_vref_mv;
}

int32_t bsp_adc_raw_to_i_ma(uint8_t cal_idx, uint16_t raw)
{
    if (cal_idx >= CAL_CH_COUNT) {
        return 0;
    }
    if (g_sys_cfg.ina_ref1_mv > 0U) {
        /* Biased REF1 mode (e.g. REF1=1.8V, REF2=GND -> V_zero=0.9V):
         * Linear across 0 mA with signed support (no V_OL deadband). */
        float zero_lsb = bsp_adc_get_ina_zero_lsb();
        float adj = (float)raw - zero_lsb - (float)g_sys_cfg.cal_offset_lsb[cal_idx];
        float ma = adj * ((float)s_vref_mv / 4095.0f) * 4.0f * g_sys_cfg.cal_gain[cal_idx];
        return (ma >= 0.0f) ? (int32_t)(ma + 0.5f) : (int32_t)(ma - 0.5f);
    }

    /* REF1=REF2=GND mode: V_OL rail-floor deadband clamp (does not shift linear region) */
    if (cal_idx == CAL_CH_I1 && g_sys_cfg.i_floor_lsb[0] > 0U && raw <= g_sys_cfg.i_floor_lsb[0]) {
        return 0;
    }
    if (cal_idx == CAL_CH_I2 && g_sys_cfg.i_floor_lsb[1] > 0U && raw <= g_sys_cfg.i_floor_lsb[1]) {
        return 0;
    }
    float adj = (float)((int32_t)raw - (int32_t)g_sys_cfg.cal_offset_lsb[cal_idx]);
    if (adj < 0.0f) {
        adj = 0.0f;
    }
    /* I_ma = adj * (vref_mv / 4095.0) * 4.0 * gain */
    float ma = adj * ((float)s_vref_mv / 4095.0f) * 4.0f * g_sys_cfg.cal_gain[cal_idx];
    return (int32_t)(ma + 0.5f);
}

uint32_t bsp_adc_get_v_scale_uv_lsb(uint8_t cal_idx)
{
    float gain = (cal_idx < CAL_CH_COUNT) ? g_sys_cfg.cal_gain[cal_idx] : 1.0f;
    /* uV/LSB = (vref_mv * 1000 / 4095.0) * (10510 / 510) * gain */
    float uv = ((float)s_vref_mv * 1000.0f / 4095.0f) * (10510.0f / 510.0f) * gain;
    return (uint32_t)(uv + 0.5f);
}

uint32_t bsp_adc_get_i_scale_ua_lsb(uint8_t cal_idx)
{
    float gain = (cal_idx < CAL_CH_COUNT) ? g_sys_cfg.cal_gain[cal_idx] : 1.0f;
    /* uA/LSB = (vref_mv * 1000 / 4095.0) * 4.0 * gain */
    float ua = ((float)s_vref_mv * 1000.0f / 4095.0f) * 4.0f * gain;
    return (uint32_t)(ua + 0.5f);
}

static void update_avg_and_vref(const bsp_power_raw_t *r)
{
    uint16_t vals[8] = {
        r->vout1, r->i1, r->vin1,
        r->vout2, r->i2, r->vin2,
        r->vrefint, r->temp
    };

    for (int i = 0; i < 8; i++) {
        if (s_avg_count == AVG_WINDOW_SIZE) {
            s_avg_sum[i] -= s_avg_ring[i][s_avg_idx];
        }
        s_avg_ring[i][s_avg_idx] = vals[i];
        s_avg_sum[i] += vals[i];
    }
    s_avg_idx = (uint8_t)((s_avg_idx + 1U) % AVG_WINDOW_SIZE);
    if (s_avg_count < AVG_WINDOW_SIZE) {
        s_avg_count++;
    }

    /* Update VREFINT & MCU temperature every 32 ticks (~32 ms) */
    if (s_avg_idx == 0U && s_avg_count == AVG_WINDOW_SIZE) {
        uint32_t vref_raw = s_avg_sum[6] / AVG_WINDOW_SIZE;
        if (vref_raw > 1000U && vref_raw < 2000U) {
            /* Nominal internal VREFINT = 1200 mV */
            uint32_t vdda = (1200U * 4095U + (vref_raw / 2U)) / vref_raw;
            if (vdda >= 2800U && vdda <= 3600U) {
                s_vref_mv = vdda;
            }
        }
        uint32_t temp_raw = s_avg_sum[7] / AVG_WINDOW_SIZE;
        /* AT32F435 datasheet: V25 = 1.27 V, Avg_Slope = -4.13 mV/degC */
        float v_ts = ((float)temp_raw * (float)s_vref_mv) / (4095.0f * 1000.0f);
        float temp_c = (1.27f - v_ts) / 0.00413f + 25.0f;
        if (temp_c > -40.0f && temp_c < 130.0f) {
            s_mcu_temp_dc = (int32_t)(temp_c * 10.0f);
        }
    }
}

void EDMA_Stream1_IRQHandler(void)
{
    if (edma_flag_get(EDMA_FDT1_FLAG) != RESET) {
        edma_flag_clear(EDMA_FDT1_FLAG);

        if (s_mode == ADC_SYNC_MODE_NORMAL) {
            uint32_t w0 = s_normal_dma_buf[0];
            uint32_t w1 = s_normal_dma_buf[1];
            uint32_t w2 = s_normal_dma_buf[2];
            uint32_t w3 = s_normal_dma_buf[3];
            uint32_t w4 = s_normal_dma_buf[4];

            bsp_power_raw_t r;
            r.vout1   = (uint16_t)(w0 & 0xFFFFU);
            r.i1      = (uint16_t)(w0 >> 16);
            r.vout2   = (uint16_t)(w1 & 0xFFFFU);
            r.i2      = (uint16_t)(w1 >> 16);
            r.vin1    = (uint16_t)(w2 & 0xFFFFU);
            r.vin2    = (uint16_t)(w2 >> 16);
            r.vrefint = (uint16_t)(w3 & 0xFFFFU);
            r.temp    = (uint16_t)(w4 & 0xFFFFU);

            update_avg_and_vref(&r);

            if (s_normal_cb) {
                s_normal_cb(&r);
            }
        } else if (s_mode == ADC_SYNC_MODE_WAVE) {
            if (!s_wave_double_buf) {
                s_wave_single_wraps++;
                if (s_wave_cb && s_wave_buf) {
                    uint32_t last = s_wave_chunk_words - s_wave_wps;
                    uint32_t w0 = s_wave_buf[last];
                    uint32_t w1 = (s_wave_wps >= 2U) ? s_wave_buf[last + 1U] : 0U;
                    s_wave_cb(w0, w1);
                }
            } else {
                uint32_t finished_blk = s_wave_cur_block;
                uint32_t next_addr = (uint32_t)(s_wave_buf + s_wave_next_block * s_wave_chunk_words);

                if (edma_memory_target_get(EDMA_STREAM1) == EDMA_MEMORY_1) {
                    edma_memory_addr_set(EDMA_STREAM1, next_addr, EDMA_MEMORY_0);
                } else {
                    edma_memory_addr_set(EDMA_STREAM1, next_addr, EDMA_MEMORY_1);
                }

                s_wave_blocks_done++;
                s_wave_cur_block = (s_wave_cur_block + 1U) % s_wave_num_blocks;
                s_wave_next_block = (s_wave_next_block + 1U) % s_wave_num_blocks;

                if (s_wave_cb && s_wave_buf) {
                    uint32_t last = (finished_blk + 1U) * s_wave_chunk_words - s_wave_wps;
                    uint32_t w0 = s_wave_buf[last];
                    uint32_t w1 = (s_wave_wps >= 2U) ? s_wave_buf[last + 1U] : 0U;
                    s_wave_cb(w0, w1);
                }
            }
        }
    }

    if (edma_flag_get(EDMA_DTERR1_FLAG) != RESET) {
        edma_flag_clear(EDMA_DTERR1_FLAG);
    }
    if (edma_flag_get(EDMA_DMERR1_FLAG) != RESET) {
        edma_flag_clear(EDMA_DMERR1_FLAG);
    }
    if (edma_flag_get(EDMA_FERR1_FLAG) != RESET) {
        edma_flag_clear(EDMA_FERR1_FLAG);
    }
}
