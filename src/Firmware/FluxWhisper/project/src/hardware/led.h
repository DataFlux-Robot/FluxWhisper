#ifndef __LED_H
#define __LED_H

#include "sys.h"

#define LED_R PBout(13)
#define LED_G PBout(14)
#define LED_B PBout(15)
#define LED_S PBout(12)

#define LED_S_PIN    		GPIO_PINS_12
#define LED_S_GPIO_PORT    	GPIOB

#define LED_R_PIN    		GPIO_PINS_13
#define LED_R_GPIO_PORT    	GPIOB

#define LED_G_PIN    		GPIO_PINS_14
#define LED_G_GPIO_PORT    	GPIOB

#define LED_B_PIN    		GPIO_PINS_15
#define LED_B_GPIO_PORT    	GPIOB

#define LED_FLASH_T 50

#define LED_1Hz 0x0F83E0
#define LED_2Hz 0x0E739C
#define LED_5Hz 0x0AAAAA
#define LED_Half 0x0FFC00
#define LED_ON 0x000000
#define LED_OFF 0xFFFFFF
#define LED_1Hz_Double 0x0A0280

void LEDInit(void);
void LEDSet(u8 v);
void LEDFlip(void);
void LEDFlash(u8 t);
void LEDSetPattern(u32 r,u32 g,u32 b);
void LEDSetSPattern(u32 s);
void LEDUpdate(void);
void LEDShutdown(void);
void LEDRestore(void);
void LEDSetRGB(u8 r,u8 g,u8 b);

#endif
