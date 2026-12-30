#include "bsp_gpio.h"
#include "bsp_clock.h"
#include "at32f435_437.h"

/* Pin definitions */
#define PIN_VBUS_SW      GPIO_PINS_5   /* PB5, high-active */
#define PIN_VCC33_SW     GPIO_PINS_6   /* PB6, high-active */
#define PIN_VCC18_SW     GPIO_PINS_7   /* PB7, high-active */
#define PIN_OE           GPIO_PINS_8   /* PB8, low-active (1 = Hi-Z off) */
#define PIN_VBUS_SEL     GPIO_PINS_9   /* PB9, input, low-active */
#define PIN_EXT_EN1      GPIO_PINS_10  /* PB10, high-active */
#define PIN_EXT_EN2      GPIO_PINS_11  /* PB11, high-active */
#define PIN_LED_D6       GPIO_PINS_12  /* PB12, low-active (follows EXT_EN2) */
#define PIN_LED_R        GPIO_PINS_13  /* PB13, low-active */
#define PIN_LED_G        GPIO_PINS_14  /* PB14, low-active */
#define PIN_LED_B        GPIO_PINS_15  /* PB15, low-active */

#define PIN_VCC33_SEL    GPIO_PINS_13  /* PC13, input, low-active */
#define PIN_VCC18_SEL    GPIO_PINS_14  /* PC14, input, low-active */
#define PIN_VCC_AUTO_SEL GPIO_PINS_15  /* PC15, input, low-active */

#define PIN_KEY1         GPIO_PINS_3   /* PH3, input, low-active */

#define KEY1_LONG_PRESS_MS  1200U

static bool s_oe_enabled = false;
static bsp_rail_t s_auto_rail = BSP_RAIL_OFF;
static bool s_ext_en[2] = {false, false};
static bool s_key1_pressed = false;
static uint8_t s_key1_cnt = 0;
static uint32_t s_key1_last_ms = 0;
static uint32_t s_key1_press_ms = 0;
static bool s_key1_long_fired = false;
static bsp_key_evt_t s_key1_evt = BSP_KEY_EVT_NONE;

/*
 * Direct-register earliest safe init called from SystemInit().
 * Forces OE=1 (Hi-Z), VCC_AUTO switches=0, EXT_EN1/2=0, D6=1 (OFF), RGB=1 (OFF)
 * BEFORE switching pins to output mode so there is zero glitch.
 */
void bsp_gpio_early_safe_init(void)
{
    /* Enable GPIOB AHB1 clock */
    CRM->ahben1_bit.gpioben = TRUE;
    __DSB();

    /* Set output latches first:
     * HIGH: PB8 (OE off), PB12 (D6 off), PB13/14/15 (RGB off)
     * LOW : PB5/6/7 (VCC_AUTO off), PB10/11 (EXT_EN1/2 off)
     */
    GPIOB->scr = (uint32_t)(PIN_OE | PIN_LED_D6 | PIN_LED_R | PIN_LED_G | PIN_LED_B);
    GPIOB->clr = (uint32_t)(PIN_VBUS_SW | PIN_VCC33_SW | PIN_VCC18_SW | PIN_EXT_EN1 | PIN_EXT_EN2);

    /* Configure PB5,6,7,8,10,11,12,13,14,15 as push-pull outputs (cfgr = 0b01) */
    uint32_t cfgr = GPIOB->cfgr;
    const uint8_t out_pins[] = {5, 6, 7, 8, 10, 11, 12, 13, 14, 15};
    for (uint32_t i = 0; i < sizeof(out_pins); i++) {
        uint32_t shift = (uint32_t)out_pins[i] * 2U;
        cfgr &= ~(0x3U << shift);
        cfgr |= (0x1U << shift);
    }
    GPIOB->omode &= ~(uint32_t)(PIN_VBUS_SW | PIN_VCC33_SW | PIN_VCC18_SW |
                                PIN_OE | PIN_EXT_EN1 | PIN_EXT_EN2 |
                                PIN_LED_D6 | PIN_LED_R | PIN_LED_G | PIN_LED_B);
    GPIOB->cfgr = cfgr;
}

void bsp_gpio_init(void)
{
    gpio_init_type gpio;

    crm_periph_clock_enable(CRM_GPIOA_PERIPH_CLOCK, TRUE);
    crm_periph_clock_enable(CRM_GPIOB_PERIPH_CLOCK, TRUE);
    crm_periph_clock_enable(CRM_GPIOC_PERIPH_CLOCK, TRUE);
    crm_periph_clock_enable(CRM_GPIOH_PERIPH_CLOCK, TRUE);

    /* Maintain safe output latches before reconfiguring */
    gpio_bits_set(GPIOB, PIN_OE | PIN_LED_D6 | PIN_LED_R | PIN_LED_G | PIN_LED_B);
    gpio_bits_reset(GPIOB, PIN_VBUS_SW | PIN_VCC33_SW | PIN_VCC18_SW | PIN_EXT_EN1 | PIN_EXT_EN2);

    gpio_default_para_init(&gpio);
    gpio.gpio_drive_strength = GPIO_DRIVE_STRENGTH_MODERATE;
    gpio.gpio_out_type = GPIO_OUTPUT_PUSH_PULL;
    gpio.gpio_mode = GPIO_MODE_OUTPUT;

    /* OE with pull-up */
    gpio.gpio_pins = PIN_OE;
    gpio.gpio_pull = GPIO_PULL_UP;
    gpio_init(GPIOB, &gpio);

    /* VCC_AUTO switches with pull-down */
    gpio.gpio_pins = PIN_VBUS_SW | PIN_VCC33_SW | PIN_VCC18_SW;
    gpio.gpio_pull = GPIO_PULL_DOWN;
    gpio_init(GPIOB, &gpio);

    /* EXT_EN1/2, D6, RGB LEDs */
    gpio.gpio_pins = PIN_EXT_EN1 | PIN_EXT_EN2 | PIN_LED_D6 | PIN_LED_R | PIN_LED_G | PIN_LED_B;
    gpio.gpio_pull = GPIO_PULL_NONE;
    gpio_init(GPIOB, &gpio);

    /* SW2 inputs (active-low with internal pull-up) */
    gpio.gpio_mode = GPIO_MODE_INPUT;
    gpio.gpio_pull = GPIO_PULL_UP;
    gpio.gpio_pins = PIN_VBUS_SEL;
    gpio_init(GPIOB, &gpio);

    gpio.gpio_pins = PIN_VCC33_SEL | PIN_VCC18_SEL | PIN_VCC_AUTO_SEL;
    gpio_init(GPIOC, &gpio);

    /* KEY1 on PH3 (external 10k pull-up + 1uF RC, active-low) */
    gpio.gpio_pins = PIN_KEY1;
    gpio.gpio_pull = GPIO_PULL_UP;
    gpio_init(GPIOH, &gpio);

    s_oe_enabled = false;
    s_auto_rail = BSP_RAIL_OFF;
    s_ext_en[0] = false;
    s_ext_en[1] = false;
    s_key1_pressed = (gpio_input_data_bit_read(GPIOH, PIN_KEY1) == RESET);
    s_key1_cnt = 0;
    s_key1_last_ms = bsp_millis();
    s_key1_press_ms = s_key1_last_ms;
    s_key1_long_fired = s_key1_pressed; /* Ignore if held across boot */
    s_key1_evt = BSP_KEY_EVT_NONE;
}

void bsp_oe_set(bool enable)
{
    s_oe_enabled = enable;
    if (enable) {
        gpio_bits_reset(GPIOB, PIN_OE); /* PB8 = 0 -> OE enabled */
    } else {
        gpio_bits_set(GPIOB, PIN_OE);   /* PB8 = 1 -> OE Hi-Z disabled */
    }
}

bool bsp_oe_get(void)
{
    return s_oe_enabled;
}

void bsp_vcc_auto_sw_set(bsp_rail_t rail)
{
    /* Always break all three first to guarantee mutual exclusion */
    gpio_bits_reset(GPIOB, PIN_VBUS_SW | PIN_VCC33_SW | PIN_VCC18_SW);
    s_auto_rail = rail;

    switch (rail) {
        case BSP_RAIL_1V8:
            gpio_bits_set(GPIOB, PIN_VCC18_SW);
            break;
        case BSP_RAIL_3V3:
            gpio_bits_set(GPIOB, PIN_VCC33_SW);
            break;
        case BSP_RAIL_5V0:
            gpio_bits_set(GPIOB, PIN_VBUS_SW);
            break;
        case BSP_RAIL_OFF:
        default:
            s_auto_rail = BSP_RAIL_OFF;
            break;
    }
}

bsp_rail_t bsp_vcc_auto_sw_get(void)
{
    return s_auto_rail;
}

void bsp_ext_en_set(uint8_t ch, bool on)
{
    if (ch == 1U) {
        s_ext_en[0] = on;
        if (on) {
            gpio_bits_set(GPIOB, PIN_EXT_EN1);
        } else {
            gpio_bits_reset(GPIOB, PIN_EXT_EN1);
        }
    } else if (ch == 2U) {
        s_ext_en[1] = on;
        if (on) {
            gpio_bits_set(GPIOB, PIN_EXT_EN2);
            gpio_bits_reset(GPIOB, PIN_LED_D6); /* D6 ON (PB12 = 0) */
        } else {
            gpio_bits_reset(GPIOB, PIN_EXT_EN2);
            gpio_bits_set(GPIOB, PIN_LED_D6);   /* D6 OFF (PB12 = 1) */
        }
    }
}

bool bsp_ext_en_get(uint8_t ch)
{
    if (ch == 1U) return s_ext_en[0];
    if (ch == 2U) return s_ext_en[1];
    return false;
}

void bsp_led_d6_set(bool on)
{
    if (on) {
        gpio_bits_reset(GPIOB, PIN_LED_D6);
    } else {
        gpio_bits_set(GPIOB, PIN_LED_D6);
    }
}

bool bsp_led_d6_get(void)
{
    return (gpio_output_data_bit_read(GPIOB, PIN_LED_D6) == RESET);
}

void bsp_led_rgb_set(bool r, bool g, bool b)
{
    /* Common-anode RGB LED1: low = ON, high = OFF */
    if (r) gpio_bits_reset(GPIOB, PIN_LED_R); else gpio_bits_set(GPIOB, PIN_LED_R);
    if (g) gpio_bits_reset(GPIOB, PIN_LED_G); else gpio_bits_set(GPIOB, PIN_LED_G);
    if (b) gpio_bits_reset(GPIOB, PIN_LED_B); else gpio_bits_set(GPIOB, PIN_LED_B);
}

bsp_sw2_pos_t bsp_sw2_read_raw(void)
{
    bool auto_sel = (gpio_input_data_bit_read(GPIOC, PIN_VCC_AUTO_SEL) == RESET);
    bool v18_sel  = (gpio_input_data_bit_read(GPIOC, PIN_VCC18_SEL)    == RESET);
    bool v33_sel  = (gpio_input_data_bit_read(GPIOC, PIN_VCC33_SEL)    == RESET);
    bool v50_sel  = (gpio_input_data_bit_read(GPIOB, PIN_VBUS_SEL)     == RESET);

    uint8_t active = (uint8_t)auto_sel + (uint8_t)v18_sel + (uint8_t)v33_sel + (uint8_t)v50_sel;
    if (active != 1U) {
        return BSP_SW2_TRANSITION;
    }
    if (auto_sel) return BSP_SW2_AUTO;
    if (v18_sel)  return BSP_SW2_1V8;
    if (v33_sel)  return BSP_SW2_3V3;
    return BSP_SW2_5V0;
}

void bsp_key_poll(void)
{
    uint32_t now = bsp_millis();
    if ((uint32_t)(now - s_key1_last_ms) < 5U) {
        return;
    }
    s_key1_last_ms = now;

    bool raw_pressed = (gpio_input_data_bit_read(GPIOH, PIN_KEY1) == RESET);
    if (raw_pressed != s_key1_pressed) {
        if (++s_key1_cnt >= 4U) {
            s_key1_pressed = raw_pressed;
            s_key1_cnt = 0;
            if (s_key1_pressed) {
                s_key1_press_ms = now;
                s_key1_long_fired = false;
            } else {
                if (!s_key1_long_fired) {
                    s_key1_evt = BSP_KEY_EVT_SHORT;
                }
            }
        }
    } else {
        s_key1_cnt = 0;
        if (s_key1_pressed && !s_key1_long_fired) {
            if ((uint32_t)(now - s_key1_press_ms) >= KEY1_LONG_PRESS_MS) {
                s_key1_long_fired = true;
                s_key1_evt = BSP_KEY_EVT_LONG;
            }
        }
    }
}

bool bsp_key1_is_pressed(void)
{
    return s_key1_pressed;
}

uint8_t bsp_key1_raw_level(void)
{
    return (gpio_input_data_bit_read(GPIOH, PIN_KEY1) != RESET) ? 1U : 0U;
}

bsp_key_evt_t bsp_key1_pop_event(void)
{
    bsp_key_evt_t evt = s_key1_evt;
    s_key1_evt = BSP_KEY_EVT_NONE;
    return evt;
}
