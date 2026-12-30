#include "at32f435_437_wk_config.h"
#include "wk_adc.h"


#include "sys.h"
#include "stdio.h"
#include "debug_usart.h"
#include "delay.h"
#include "timer.h"
#include "led.h"
#include "ports_ctrl.h"
#include "usart.h"
#include "power_ctrl.h"

volatile u32 timecnt[4];

u8 t=0;

int main(void)
{
    wk_system_clock_config();

    wk_nvic_config();
    DebugUSARTInit(921600);
    DelayInit();
    printf("Hello Flux whisper.\r\n");
    MainClockInit();
    PortsInit();
    PWRCtrlInit();

    LEDInit();
    LEDSetRGB(0,1,1);
	LEDSetPattern(LED_OFF,LED_OFF,LED_1Hz);
    LEDSetSPattern(LED_1Hz);

    PortsEnableOutput();

    USARTInit(921600);

    while(1)
    {
        // 10Hz update
        if(timecnt[0]>=10000)
		{
            timecnt[0]=0;
            LEDUpdate();
            PortsUpdate();
        }
        // 100Hz update
        if(timecnt[1]>=1000)
		{
            timecnt[1]=0;
        }

        if(timecnt[2]>=10000)
		{
            timecnt[2]=0;
        }
        // 1Hz update
        if(timecnt[3]>=100000)
		{
            timecnt[3]=0;
            PWRCtrlSet(0,t);
            PWRCtrlSet(1,t);
            if(VCC_AUTO_SEL==0)
            {
                t=1;
            }
            else
            {
                t=0;
            }
        }
    }
}

void TMR1_BRK_TMR9_IRQHandler(void)
{
	u8 i;
	if(tmr_interrupt_flag_get(TMR9,TMR_OVF_FLAG)!=RESET)
	{
		tmr_flag_clear(TMR9,TMR_OVF_FLAG);
		for(i=0;i<4;i++)
		{
			timecnt[i]++;
		}
	}
}
