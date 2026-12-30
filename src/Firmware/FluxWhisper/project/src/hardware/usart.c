#include "usart.h"

static u8  usart_rx_ring[USART_RX_BUF_SIZE];
static volatile u16 usart_rx_head = 0;
static volatile u16 usart_rx_tail = 0;

static volatile u8 usart_tx_busy = 0;

#define DMA_RX_BUF_SIZE  512
static u8 dma_rx_buf[DMA_RX_BUF_SIZE];
static u16 dma_rx_last_pos = 0;

static void usart_push_rx(u8 byte)
{
    u16 next = (usart_rx_head + 1) % USART_RX_BUF_SIZE;
    if (next != usart_rx_tail) 
    {
        usart_rx_ring[usart_rx_head] = byte;
        usart_rx_head = next;
    }
}

static void usart_process_dma_rx(void)
{
    u16 pos = DMA_RX_BUF_SIZE - dma_data_number_get(DMA1_CHANNEL2);
    if (pos == dma_rx_last_pos) return;

    if (pos > dma_rx_last_pos) 
    {
        for (u16 i = dma_rx_last_pos; i < pos; i++)
            usart_push_rx(dma_rx_buf[i]);
    } 
    else 
    {
        for (u16 i = dma_rx_last_pos; i < DMA_RX_BUF_SIZE; i++)
            usart_push_rx(dma_rx_buf[i]);
        for (u16 i = 0; i < pos; i++)
            usart_push_rx(dma_rx_buf[i]);
    }
    dma_rx_last_pos = pos;
}

static void usart_dma_init(void)
{
    dma_init_type dma_init_struct;
    crm_periph_clock_enable(CRM_DMA1_PERIPH_CLOCK, TRUE);

    /* Channel1: TX (Memory -> Peripheral) */
    dma_reset(DMA1_CHANNEL1);
    dma_default_para_init(&dma_init_struct);
    dma_init_struct.direction            = DMA_DIR_MEMORY_TO_PERIPHERAL;
    dma_init_struct.memory_data_width    = DMA_MEMORY_DATA_WIDTH_BYTE;
    dma_init_struct.memory_inc_enable    = TRUE;
    dma_init_struct.peripheral_base_addr = (u32)&UART7->dt;
    dma_init_struct.peripheral_data_width= DMA_PERIPHERAL_DATA_WIDTH_BYTE;
    dma_init_struct.peripheral_inc_enable= FALSE;
    dma_init_struct.priority             = DMA_PRIORITY_HIGH;
    dma_init_struct.loop_mode_enable     = FALSE;
    dma_init(DMA1_CHANNEL1, &dma_init_struct);

    dma_interrupt_enable(DMA1_CHANNEL1, DMA_FDT_INT, TRUE);
    nvic_irq_enable(DMA1_Channel1_IRQn, 1, 0);
    dmamux_enable(DMA1, TRUE);
    dmamux_init(DMA1MUX_CHANNEL1, DMAMUX_DMAREQ_ID_UART7_TX);

    /* Channel2: RX (Peripheral -> Memory, circular) */
    dma_reset(DMA1_CHANNEL2);
    dma_default_para_init(&dma_init_struct);
    dma_init_struct.buffer_size          = DMA_RX_BUF_SIZE;
    dma_init_struct.direction            = DMA_DIR_PERIPHERAL_TO_MEMORY;
    dma_init_struct.memory_base_addr     = (u32)dma_rx_buf;
    dma_init_struct.memory_data_width    = DMA_MEMORY_DATA_WIDTH_BYTE;
    dma_init_struct.memory_inc_enable    = TRUE;
    dma_init_struct.peripheral_base_addr = (u32)&UART7->dt;
    dma_init_struct.peripheral_data_width= DMA_PERIPHERAL_DATA_WIDTH_BYTE;
    dma_init_struct.peripheral_inc_enable= FALSE;
    dma_init_struct.priority             = DMA_PRIORITY_HIGH;
    dma_init_struct.loop_mode_enable     = TRUE;
    dma_init(DMA1_CHANNEL2, &dma_init_struct);

    dmamux_init(DMA1MUX_CHANNEL2, DMAMUX_DMAREQ_ID_UART7_RX);
    dma_channel_enable(DMA1_CHANNEL2, TRUE);
}

void USARTInit(u32 baud)
{
    gpio_init_type gpio_init_struct;
    gpio_default_para_init(&gpio_init_struct);

    crm_periph_clock_enable(CRM_GPIOB_PERIPH_CLOCK, TRUE);
	crm_periph_clock_enable(CRM_UART7_PERIPH_CLOCK, TRUE);
    crm_periph_clock_enable(CRM_DMA1_PERIPH_CLOCK, TRUE);
    
    gpio_pin_mux_config(MCU_TX_GPIO_PORT, GPIO_PINS_SOURCE4, GPIO_MUX_8);
    gpio_init_struct.gpio_drive_strength = GPIO_DRIVE_STRENGTH_MODERATE;
    gpio_init_struct.gpio_out_type = GPIO_OUTPUT_PUSH_PULL;
    gpio_init_struct.gpio_mode = GPIO_MODE_MUX;
    gpio_init_struct.gpio_pins = MCU_TX_PIN;
    gpio_init_struct.gpio_pull = GPIO_PULL_NONE;
    gpio_init(MCU_TX_GPIO_PORT, &gpio_init_struct);

    gpio_pin_mux_config(MCU_RX_GPIO_PORT, GPIO_PINS_SOURCE3, GPIO_MUX_8);
    gpio_init_struct.gpio_drive_strength = GPIO_DRIVE_STRENGTH_MODERATE;
    gpio_init_struct.gpio_out_type = GPIO_OUTPUT_PUSH_PULL;
    gpio_init_struct.gpio_mode = GPIO_MODE_MUX;
    gpio_init_struct.gpio_pins = MCU_RX_PIN;
    gpio_init_struct.gpio_pull = GPIO_PULL_NONE;
    gpio_init(MCU_RX_GPIO_PORT, &gpio_init_struct);

    usart_init(UART7, baud, USART_DATA_8BITS, USART_STOP_1_BIT);
    usart_transmitter_enable(UART7, TRUE);
    usart_receiver_enable(UART7, TRUE);
    usart_parity_selection_config(UART7, USART_PARITY_NONE);
    usart_hardware_flow_control_set(UART7, USART_HARDWARE_FLOW_NONE);

    usart_dma_transmitter_enable(UART7, TRUE);
    usart_dma_receiver_enable(UART7, TRUE);
    usart_interrupt_enable(UART7, USART_IDLE_INT, TRUE);
    nvic_irq_enable(UART7_IRQn, 1, 1);

    usart_dma_init(); 

    usart_enable(UART7, TRUE);

}

void USARTSend(u8 *data, u16 len)
{
    for (u16 i = 0; i < len; i++) 
    {
        while (usart_flag_get(UART7, USART_TDBE_FLAG) == RESET);
        usart_data_transmit(UART7, data[i]);
    }
    while (usart_flag_get(UART7, USART_TDC_FLAG) == RESET);
}

int USARTSendDMA(const u8 *buf, u16 len)
{
    if (!buf || len == 0 || len > USART_TX_MAX_LEN || usart_tx_busy)
        return -1;

    usart_tx_busy = 1;
    dma_channel_enable(DMA1_CHANNEL1, FALSE);
    //dma_memory_addr_set(DMA1_CHANNEL1, (u32)buf);
    DMA1_CHANNEL1->maddr=(u32)buf;
    dma_data_number_set(DMA1_CHANNEL1, len);
    dma_channel_enable(DMA1_CHANNEL1, TRUE);
    return 0;
}

u8 USARTIsTxBusy(void)
{
    return usart_tx_busy;
}

u16 USARTRxAvailable(void)
{
    return (usart_rx_head >= usart_rx_tail) ?
           (usart_rx_head - usart_rx_tail) :
           (USART_RX_BUF_SIZE - usart_rx_tail + usart_rx_head);
}

u16 USARTRead(u8 *buf, u16 len)
{
    u16 cnt = 0;
    while (cnt < len && usart_rx_head != usart_rx_tail) 
    {
        buf[cnt++] = usart_rx_ring[usart_rx_tail];
        usart_rx_tail = (usart_rx_tail + 1) % USART_RX_BUF_SIZE;
    }
    return cnt;
}

void USARTFlushRx(void)
{
    usart_rx_head = usart_rx_tail = 0;
    dma_rx_last_pos = 0;
}

void UART7_IRQHandler(void)
{
    if (usart_flag_get(UART7, USART_IDLEF_FLAG) != RESET) 
    {
        usart_flag_clear(UART7, USART_IDLEF_FLAG);
        (void)usart_data_receive(UART7);
        usart_process_dma_rx();
    }
}

void DMA1_Channel1_IRQHandler(void)
{
    if (dma_flag_get(DMA1_FDT1_FLAG) != RESET) 
    {
        dma_flag_clear(DMA1_FDT1_FLAG);
        dma_channel_enable(DMA1_CHANNEL1, FALSE);
        usart_tx_busy = 0;
    }
}
