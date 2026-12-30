#ifndef BSP_GPIO_H
#define BSP_GPIO_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    BSP_SW2_TRANSITION = 0,
    BSP_SW2_AUTO       = 1,
    BSP_SW2_1V8        = 2,
    BSP_SW2_3V3        = 3,
    BSP_SW2_5V0        = 4
} bsp_sw2_pos_t;

typedef enum {
    BSP_RAIL_OFF = 0,
    BSP_RAIL_1V8 = 1,
    BSP_RAIL_3V3 = 2,
    BSP_RAIL_5V0 = 3
} bsp_rail_t;

/* Called at very start of SystemInit() to immediately disable OE & all switches */
void bsp_gpio_early_safe_init(void);

/* Full GPIO initialization after clock setup */
void bsp_gpio_init(void);

/* OE control (PB8 active-low: enable=true -> PB8=0, enable=false -> PB8=1) */
void bsp_oe_set(bool enable);
bool bsp_oe_get(void);

/* VCC_AUTO load switches (TPS22917): PB7=1.8V, PB6=3.3V, PB5=5.0V (mutually exclusive) */
void bsp_vcc_auto_sw_set(bsp_rail_t rail);
bsp_rail_t bsp_vcc_auto_sw_get(void);

/* External high-side power switches (LM74502): ch=1(PB10), ch=2(PB11)
 * Setting ch=2 ALWAYS synchronizes D6 (PB12, active-low) immediately. */
void bsp_ext_en_set(uint8_t ch, bool on);
bool bsp_ext_en_get(uint8_t ch);

/* D6 status LED (PB12 active-low) - normally follows EXT_EN2 */
void bsp_led_d6_set(bool on);
bool bsp_led_d6_get(void);

/* RGB LED1 (PB13=R, PB14=G, PB15=B, common-anode active-low) */
void bsp_led_rgb_set(bool r, bool g, bool b);

/* Raw SW2 2P4T selector read (PC15=AUTO, PC14=1V8, PC13=3V3, PB9=5V0, active-low) */
bsp_sw2_pos_t bsp_sw2_read_raw(void);

/* KEY1 (PH3 active-low) debounced polling & short/long press events */
typedef enum {
    BSP_KEY_EVT_NONE  = 0,
    BSP_KEY_EVT_SHORT = 1,
    BSP_KEY_EVT_LONG  = 2
} bsp_key_evt_t;

void bsp_key_poll(void);
bool bsp_key1_is_pressed(void);
uint8_t bsp_key1_raw_level(void);
bsp_key_evt_t bsp_key1_pop_event(void);

#ifdef __cplusplus
}
#endif

#endif /* BSP_GPIO_H */
