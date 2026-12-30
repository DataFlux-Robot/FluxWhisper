#include "power_ctrl.h"

PowerCtrlState powerCtrl;

void PWRCtrlInit(void)
{
    gpio_init_type gpio_init_struct;
    
	crm_periph_clock_enable(CRM_GPIOB_PERIPH_CLOCK, TRUE);
	gpio_default_para_init(&gpio_init_struct);	
	gpio_bits_reset(EXT_EN1_GPIO_PORT, EXT_EN1_PIN | EXT_EN2_PIN);
	gpio_init_struct.gpio_drive_strength = GPIO_DRIVE_STRENGTH_MODERATE;
    gpio_init_struct.gpio_out_type = GPIO_OUTPUT_PUSH_PULL;
    gpio_init_struct.gpio_mode = GPIO_MODE_OUTPUT;
    gpio_init_struct.gpio_pins = EXT_EN1_PIN | EXT_EN2_PIN;
    gpio_init_struct.gpio_pull = GPIO_PULL_NONE;
    gpio_init(EXT_EN1_GPIO_PORT, &gpio_init_struct);

    powerCtrl.ch[0]=0;
    powerCtrl.ch[1]=0;

}

void PWRCtrlSet(u8 ch,u8 state)
{
    if(ch==0)
    {
        powerCtrl.ch[ch]=state;
        EXT_EN1=state;
    }
    else if(ch==1)
    {
        powerCtrl.ch[ch]=state;
        EXT_EN2=state;
    }
}