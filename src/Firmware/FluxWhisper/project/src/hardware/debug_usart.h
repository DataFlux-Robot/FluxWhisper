#ifndef __DEBUG_USART_H
#define __DEBUG_USART_H

#include "sys.h"

#define USART_BUF_LEN  	512

#define DEBUG_TX_PIN    GPIO_PINS_9
#define DEBUG_TX_GPIO_PORT    GPIOA
#define DEBUG_RX_PIN    GPIO_PINS_10
#define DEBUG_RX_GPIO_PORT    GPIOA

extern u8 debug_cmd_buff[USART_BUF_LEN];
extern s16 debug_cmd_length;
extern u8 debug_cmd_ready;

void DebugUSARTInit(u32 baud);
void DebugUSARTSend(u8* data,u32 len);
void DebugUSARTGetCmd(void);




#endif