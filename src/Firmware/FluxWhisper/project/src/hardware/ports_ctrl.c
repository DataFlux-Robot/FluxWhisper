#include "ports_ctrl.h"
#include "led.h"

u8 ports_last_sw;
u8 ports_output_enabled;

void PortsInit(void)
{
    // Init GPIO
    gpio_init_type gpio_init_struct;

    crm_periph_clock_enable(CRM_GPIOB_PERIPH_CLOCK, TRUE);
    crm_periph_clock_enable(CRM_GPIOC_PERIPH_CLOCK, TRUE);
    // OE
    gpio_default_para_init(&gpio_init_struct);	
	gpio_init_struct.gpio_drive_strength = GPIO_DRIVE_STRENGTH_MODERATE;
    gpio_init_struct.gpio_out_type = GPIO_OUTPUT_PUSH_PULL;
    gpio_init_struct.gpio_mode = GPIO_MODE_OUTPUT;
    gpio_init_struct.gpio_pins = PORT_OE_PIN;
    gpio_init_struct.gpio_pull = GPIO_PULL_UP;
    gpio_init(PORT_OE_GPIO_PORT, &gpio_init_struct);

    PORTS_OE=1;
    ports_output_enabled=0;

    // Power switch
    gpio_bits_reset(GPIOB, VBUS_SW_PIN | VCC33_SW_PIN | VCC18_SW_PIN);
    gpio_init_struct.gpio_pins = VBUS_SW_PIN | VCC33_SW_PIN | VCC18_SW_PIN;
    gpio_init_struct.gpio_pull = GPIO_PULL_DOWN;
    gpio_init(GPIOB, &gpio_init_struct);
    VBUS_SW=0;
    VCC33_SW=0;
    VCC18_SW=0;

    // Power selection sens
    gpio_init_struct.gpio_mode = GPIO_MODE_INPUT;
    gpio_init_struct.gpio_pins = VBUS_SEL_PIN;
    gpio_init_struct.gpio_pull = GPIO_PULL_UP;
    gpio_init(VBUS_SEL_GPIO_PORT, &gpio_init_struct);

    gpio_init_struct.gpio_pins = VCC33_SEL_PIN | VCC18_SEL_PIN | VCC_AUTO_SEL_PIN;
    gpio_init(GPIOC, &gpio_init_struct);
}

void ports_set_led()
{
    u32 p=LED_ON;
    if(ports_output_enabled==1)
        p=LED_1Hz;
    switch(ports_last_sw)
    {
        case PORTS_LEVEL_5V:
            LEDSetPattern(p,LED_OFF,LED_OFF);
        break;
        case PORTS_LEVEL_3V3:
            LEDSetPattern(LED_OFF,p,LED_OFF);
        break;
        case PORTS_LEVEL_1V8:
            LEDSetPattern(LED_OFF,LED_OFF,p);
        break;
        default:
             LEDSetPattern(p,p,p);
        break;
    }

}

void ports_check_sw(void)
{
    // check switch selection
    u8 curr=ports_last_sw;
    if(VBUS_SEL==0)
        curr=PORTS_LEVEL_5V;
    else if(VCC33_SEL==0)
        curr=PORTS_LEVEL_3V3;
    else if(VCC18_SEL==0)
        curr=PORTS_LEVEL_1V8;
    else if(VCC_AUTO_SEL==0)
        curr=PORTS_LEVEL_AUTO;
    if(curr!=ports_last_sw)
    {
        ports_last_sw=curr;
        ports_set_led();
    }
    
}

void PortsUpdate(void)
{
    ports_check_sw();

}

void PortsEnableOutput(void)
{
    if(ports_output_enabled==0)
    {
        ports_output_enabled=1;
        ports_set_led();
    }
    PORTS_OE=0;
}

void PortsDisableOutput(void)
{
    if(ports_output_enabled==1)
    {
        ports_output_enabled=0;
        ports_set_led();
    }
    PORTS_OE=1;
}
