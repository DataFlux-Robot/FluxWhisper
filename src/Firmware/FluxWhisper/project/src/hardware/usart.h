#ifndef __USART_H
#define __USART_H

#include "sys.h"



#define MCU_RX_PIN    GPIO_PINS_3
#define MCU_RX_GPIO_PORT    GPIOB
#define MCU_TX_PIN    GPIO_PINS_4
#define MCU_TX_GPIO_PORT    GPIOB

#define USART_RX_BUF_SIZE   1024
#define USART_TX_MAX_LEN    2048

typedef void (*usart_rx_callback_t)(uint8_t *data, uint16_t len);

void USARTInit(u32 baud);

void USARTSend(u8 *data, u16 len);          // 阻塞发送
int  USARTSendDMA(const u8 *buf, u16 len);  // DMA 非阻塞，0 成功，-1 忙/参数错误
u8   USARTIsTxBusy(void);

u16  USARTRxAvailable(void);
u16  USARTRead(u8 *buf, u16 len);
void USARTFlushRx(void);

#endif