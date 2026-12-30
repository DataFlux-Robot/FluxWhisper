#include "bsp_uart.h"
#include "at32f435_437.h"
#include <stdarg.h>
#include <stdio.h>

#define UART7_DMA_RX_SIZE   4096U
#define UART7_DMA_TX_CHUNK  32768U

static uint8_t s_rx_dma_buf[UART7_DMA_RX_SIZE];
static uint32_t s_rx_rd_pos = 0;

static volatile bool s_tx_busy = false;
static const uint8_t *volatile s_tx_ptr = NULL;
static volatile uint32_t s_tx_rem = 0;
static volatile bsp_uart_tx_done_cb_t s_tx_cb = NULL;

void bsp_debug_uart_init(uint32_t baud)
{
    gpio_init_type gpio;

    crm_periph_clock_enable(CRM_GPIOA_PERIPH_CLOCK, TRUE);
    crm_periph_clock_enable(CRM_USART1_PERIPH_CLOCK, TRUE);

    gpio_default_para_init(&gpio);
    gpio.gpio_drive_strength = GPIO_DRIVE_STRENGTH_MODERATE;
    gpio.gpio_out_type = GPIO_OUTPUT_PUSH_PULL;
    gpio.gpio_mode = GPIO_MODE_MUX;
    gpio.gpio_pull = GPIO_PULL_NONE;

    gpio_pin_mux_config(GPIOA, GPIO_PINS_SOURCE9, GPIO_MUX_7);
    gpio.gpio_pins = GPIO_PINS_9;
    gpio_init(GPIOA, &gpio);

    gpio_pin_mux_config(GPIOA, GPIO_PINS_SOURCE10, GPIO_MUX_7);
    gpio.gpio_pins = GPIO_PINS_10;
    gpio.gpio_pull = GPIO_PULL_UP;
    gpio_init(GPIOA, &gpio);

    usart_reset(USART1);
    usart_init(USART1, baud, USART_DATA_8BITS, USART_STOP_1_BIT);
    usart_parity_selection_config(USART1, USART_PARITY_NONE);
    usart_hardware_flow_control_set(USART1, USART_HARDWARE_FLOW_NONE);
    usart_transmitter_enable(USART1, TRUE);
    usart_receiver_enable(USART1, TRUE);
    usart_enable(USART1, TRUE);
}

void bsp_log(const char *fmt, ...)
{
    char buf[256];
    va_list args;
    va_start(args, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);

    if (n <= 0) {
        return;
    }
    if ((size_t)n >= sizeof(buf)) {
        n = (int)sizeof(buf) - 1;
    }
    for (int i = 0; i < n; i++) {
        while (usart_flag_get(USART1, USART_TDBE_FLAG) == RESET) {
        }
        usart_data_transmit(USART1, (uint16_t)(uint8_t)buf[i]);
    }
}

static void uart7_kick_next_tx_chunk(void)
{
    uint32_t chunk = (s_tx_rem > UART7_DMA_TX_CHUNK) ? UART7_DMA_TX_CHUNK : s_tx_rem;
    const uint8_t *ptr = s_tx_ptr;

    s_tx_ptr += chunk;
    s_tx_rem -= chunk;

    dma_channel_enable(DMA1_CHANNEL1, FALSE);
    dma_flag_clear(DMA1_GL1_FLAG);
    DMA1_CHANNEL1->maddr = (uint32_t)ptr;
    dma_data_number_set(DMA1_CHANNEL1, (uint16_t)chunk);
    dma_channel_enable(DMA1_CHANNEL1, TRUE);
}

void bsp_uart7_init(uint32_t baud)
{
    gpio_init_type gpio;
    dma_init_type dma;

    crm_periph_clock_enable(CRM_GPIOB_PERIPH_CLOCK, TRUE);
    crm_periph_clock_enable(CRM_UART7_PERIPH_CLOCK, TRUE);
    crm_periph_clock_enable(CRM_DMA1_PERIPH_CLOCK, TRUE);

    /* PB4 = UART7_TX (reset default NJTRST -> MUX8), PB3 = UART7_RX (reset default JTDO -> MUX8) */
    gpio_default_para_init(&gpio);
    gpio.gpio_drive_strength = GPIO_DRIVE_STRENGTH_STRONGER;
    gpio.gpio_out_type = GPIO_OUTPUT_PUSH_PULL;
    gpio.gpio_mode = GPIO_MODE_MUX;

    gpio_pin_mux_config(GPIOB, GPIO_PINS_SOURCE4, GPIO_MUX_8);
    gpio.gpio_pins = GPIO_PINS_4;
    gpio.gpio_pull = GPIO_PULL_UP;
    gpio_init(GPIOB, &gpio);

    gpio_pin_mux_config(GPIOB, GPIO_PINS_SOURCE3, GPIO_MUX_8);
    gpio.gpio_pins = GPIO_PINS_3;
    gpio.gpio_pull = GPIO_PULL_UP;
    gpio_init(GPIOB, &gpio);

    usart_reset(UART7);
    usart_init(UART7, baud, USART_DATA_8BITS, USART_STOP_1_BIT);
    usart_parity_selection_config(UART7, USART_PARITY_NONE);
    usart_hardware_flow_control_set(UART7, USART_HARDWARE_FLOW_NONE);
    usart_transmitter_enable(UART7, TRUE);
    usart_receiver_enable(UART7, TRUE);

    /* DMA1 Channel 1: UART7 TX */
    dmamux_enable(DMA1, TRUE);

    dma_reset(DMA1_CHANNEL1);
    dma_default_para_init(&dma);
    dma.direction             = DMA_DIR_MEMORY_TO_PERIPHERAL;
    dma.memory_data_width     = DMA_MEMORY_DATA_WIDTH_BYTE;
    dma.memory_inc_enable     = TRUE;
    dma.peripheral_base_addr  = (uint32_t)&UART7->dt;
    dma.peripheral_data_width = DMA_PERIPHERAL_DATA_WIDTH_BYTE;
    dma.peripheral_inc_enable = FALSE;
    dma.priority              = DMA_PRIORITY_HIGH;
    dma.loop_mode_enable      = FALSE;
    dma_init(DMA1_CHANNEL1, &dma);
    dmamux_init(DMA1MUX_CHANNEL1, DMAMUX_DMAREQ_ID_UART7_TX);

    dma_interrupt_enable(DMA1_CHANNEL1, DMA_FDT_INT, TRUE);
    nvic_irq_enable(DMA1_Channel1_IRQn, 3, 0);

    /* DMA1 Channel 2: UART7 RX circular */
    dma_reset(DMA1_CHANNEL2);
    dma_default_para_init(&dma);
    dma.buffer_size           = UART7_DMA_RX_SIZE;
    dma.direction             = DMA_DIR_PERIPHERAL_TO_MEMORY;
    dma.memory_base_addr      = (uint32_t)s_rx_dma_buf;
    dma.memory_data_width     = DMA_MEMORY_DATA_WIDTH_BYTE;
    dma.memory_inc_enable     = TRUE;
    dma.peripheral_base_addr  = (uint32_t)&UART7->dt;
    dma.peripheral_data_width = DMA_PERIPHERAL_DATA_WIDTH_BYTE;
    dma.peripheral_inc_enable = FALSE;
    dma.priority              = DMA_PRIORITY_VERY_HIGH;
    dma.loop_mode_enable      = TRUE;
    dma_init(DMA1_CHANNEL2, &dma);
    dmamux_init(DMA1MUX_CHANNEL2, DMAMUX_DMAREQ_ID_UART7_RX);

    s_rx_rd_pos = 0;
    s_tx_busy = false;
    s_tx_ptr = NULL;
    s_tx_rem = 0;
    s_tx_cb = NULL;

    dma_channel_enable(DMA1_CHANNEL2, TRUE);
    usart_dma_transmitter_enable(UART7, TRUE);
    usart_dma_receiver_enable(UART7, TRUE);

    /* Clear any pending IDLE/error flags and enable IDLE interrupt */
    usart_flag_clear(UART7, USART_IDLEF_FLAG | USART_ROERR_FLAG | USART_FERR_FLAG | USART_NERR_FLAG);
    usart_interrupt_enable(UART7, USART_IDLE_INT, TRUE);
    nvic_irq_enable(UART7_IRQn, 3, 0);

    usart_enable(UART7, TRUE);
}

void bsp_uart7_rx_poll_errors(void)
{
    if (usart_flag_get(UART7, USART_ROERR_FLAG) != RESET ||
        usart_flag_get(UART7, USART_FERR_FLAG) != RESET ||
        usart_flag_get(UART7, USART_NERR_FLAG) != RESET) {
        (void)UART7->sts;
        (void)UART7->dt;
    }
}

uint32_t bsp_uart7_rx_available(void)
{
    uint32_t wr_pos = UART7_DMA_RX_SIZE - (uint32_t)dma_data_number_get(DMA1_CHANNEL2);
    if (wr_pos >= UART7_DMA_RX_SIZE) {
        wr_pos = 0;
    }
    if (wr_pos >= s_rx_rd_pos) {
        return wr_pos - s_rx_rd_pos;
    }
    return UART7_DMA_RX_SIZE - s_rx_rd_pos + wr_pos;
}

uint32_t bsp_uart7_rx_read(uint8_t *dst, uint32_t max_len)
{
    if (!dst || max_len == 0U) {
        return 0U;
    }
    uint32_t wr_pos = UART7_DMA_RX_SIZE - (uint32_t)dma_data_number_get(DMA1_CHANNEL2);
    if (wr_pos >= UART7_DMA_RX_SIZE) {
        wr_pos = 0;
    }

    uint32_t count = 0;
    while (count < max_len && s_rx_rd_pos != wr_pos) {
        dst[count++] = s_rx_dma_buf[s_rx_rd_pos++];
        if (s_rx_rd_pos >= UART7_DMA_RX_SIZE) {
            s_rx_rd_pos = 0;
        }
    }
    return count;
}

bool bsp_uart7_tx_busy(void)
{
    return s_tx_busy;
}

bool bsp_uart7_tx_dma_start(const uint8_t *data, uint32_t len, bsp_uart_tx_done_cb_t cb)
{
    if (!data || len == 0U || s_tx_busy) {
        return false;
    }

    s_tx_busy = true;
    s_tx_ptr = data;
    s_tx_rem = len;
    s_tx_cb = cb;

    uart7_kick_next_tx_chunk();
    return true;
}

void bsp_uart7_tx_blocking(const uint8_t *data, uint32_t len)
{
    if (!data || len == 0U) {
        return;
    }
    while (s_tx_busy) {
    }
    for (uint32_t i = 0; i < len; i++) {
        while (usart_flag_get(UART7, USART_TDBE_FLAG) == RESET) {
        }
        usart_data_transmit(UART7, (uint16_t)data[i]);
    }
    while (usart_flag_get(UART7, USART_TDC_FLAG) == RESET) {
    }
}

void UART7_IRQHandler(void)
{
    if (usart_flag_get(UART7, USART_IDLEF_FLAG) != RESET) {
        (void)UART7->sts;
        (void)UART7->dt;
    }
    if (usart_flag_get(UART7, USART_ROERR_FLAG) != RESET) {
        (void)UART7->sts;
        (void)UART7->dt;
    }
}

void DMA1_Channel1_IRQHandler(void)
{
    if (dma_flag_get(DMA1_FDT1_FLAG) != RESET) {
        dma_flag_clear(DMA1_FDT1_FLAG);
        dma_channel_enable(DMA1_CHANNEL1, FALSE);

        if (s_tx_rem > 0U) {
            uart7_kick_next_tx_chunk();
        } else {
            bsp_uart_tx_done_cb_t cb = s_tx_cb;
            s_tx_cb = NULL;
            s_tx_busy = false;
            if (cb) {
                cb();
            }
        }
    }
}
