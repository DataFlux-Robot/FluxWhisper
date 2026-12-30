#ifndef __PORTS_CTRL_H
#define __PORTS_CTRL_H

#include "sys.h"

#define PORTS_OE        PBout(8)

#define VBUS_SW         PBout(5)
#define VCC33_SW        PBout(6)
#define VCC18_SW        PBout(7)

#define VBUS_SEL        PBin(9)
#define VCC33_SEL       PCin(13)
#define VCC18_SEL       PCin(14)
#define VCC_AUTO_SEL    PCin(15)

#define VBUS_SW_PIN    GPIO_PINS_5
#define VBUS_SW_GPIO_PORT    GPIOB

#define VCC33_SW_PIN    GPIO_PINS_6
#define VCC33_SW_GPIO_PORT    GPIOB

#define VCC18_SW_PIN    GPIO_PINS_7
#define VCC18_SW_GPIO_PORT    GPIOB

#define PORT_OE_PIN    GPIO_PINS_8
#define PORT_OE_GPIO_PORT    GPIOB

#define VBUS_SEL_PIN    GPIO_PINS_9
#define VBUS_SEL_GPIO_PORT    GPIOB

#define VCC33_SEL_PIN    GPIO_PINS_13
#define VCC33_SEL_GPIO_PORT    GPIOC

#define VCC18_SEL_PIN    GPIO_PINS_14
#define VCC18_SEL_GPIO_PORT    GPIOC

#define VCC_AUTO_SEL_PIN    GPIO_PINS_15
#define VCC_AUTO_SEL_GPIO_PORT    GPIOC

#define PORTS_LEVEL_5V      0
#define PORTS_LEVEL_3V3     1
#define PORTS_LEVEL_1V8     2
#define PORTS_LEVEL_AUTO    3


void PortsInit(void);

void PortsUpdate(void);

void PortsEnableOutput(void);
void PortsDisableOutput(void);

#endif
