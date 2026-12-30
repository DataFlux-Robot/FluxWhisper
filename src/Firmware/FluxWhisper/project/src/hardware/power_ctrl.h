#ifndef __POWER_CTRL_H
#define __POWER_CTRL_H

#include "sys.h"

#define EXT_EN1_PIN    GPIO_PINS_10
#define EXT_EN1_GPIO_PORT    GPIOB
#define EXT_EN2_PIN    GPIO_PINS_11
#define EXT_EN2_GPIO_PORT    GPIOB

#define EXT_EN1 PBout(10)
#define EXT_EN2 PBout(11)

#define PWR_ON  1
#define PWR_OFF 0

typedef struct 
{
    u8 ch[2];
} PowerCtrlState;

extern PowerCtrlState powerCtrl;

void PWRCtrlInit(void);
void PWRCtrlSet(u8 ch,u8 state);


#endif