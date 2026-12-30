#ifndef BSP_UART_H
#define BSP_UART_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*bsp_uart_tx_done_cb_t)(void);

/* Initialize USART1 (PA9/PA10, 115200 8N1) for debug logs */
void bsp_debug_uart_init(uint32_t baud);
void bsp_log(const char *fmt, ...);

/* Initialize UART7 (PB4 TX / PB3 RX, fixed 6 Mbps 8N1) with DMA RX circular + DMA TX chunked */
void bsp_uart7_init(uint32_t baud);

/* Non-blocking RX read from circular DMA buffer */
uint32_t bsp_uart7_rx_available(void);
uint32_t bsp_uart7_rx_read(uint8_t *dst, uint32_t max_len);
void bsp_uart7_rx_poll_errors(void);

/* Async DMA TX supporting arbitrary length (>64 KB auto-chunked in ISR) */
bool bsp_uart7_tx_busy(void);
bool bsp_uart7_tx_dma_start(const uint8_t *data, uint32_t len, bsp_uart_tx_done_cb_t cb);
void bsp_uart7_tx_blocking(const uint8_t *data, uint32_t len);

#ifdef __cplusplus
}
#endif

#endif /* BSP_UART_H */
