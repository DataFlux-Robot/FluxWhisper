#ifndef APP_LED_H
#define APP_LED_H

#include "app_level.h"
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void app_led_init(void);
void app_led_poll(void);

/* Temporarily blink the sensed rail color (e.g., KEY1 short-press hint in manual SW2 mode) */
void app_led_hint_sense(app_sense_suggest_t suggested, uint32_t duration_ms);

/* Brief visual feedback when KEY1 long-press forces all outputs OFF */
void app_led_notify_all_off(void);

#ifdef __cplusplus
}
#endif

#endif /* APP_LED_H */
