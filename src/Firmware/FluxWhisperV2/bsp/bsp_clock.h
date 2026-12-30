#ifndef BSP_CLOCK_H
#define BSP_CLOCK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void bsp_clock_init(void);
void bsp_clock_systick_isr(void);

uint32_t bsp_millis(void);
uint32_t bsp_micros(void);
void bsp_delay_ms(uint32_t ms);
void bsp_delay_us(uint32_t us);

void bsp_iwdg_init(uint32_t timeout_ms);
void bsp_iwdg_feed(void);
bool bsp_was_wdt_reset(void);

void bsp_get_uid_hex(char *out, size_t max_len);

#ifdef __cplusplus
}
#endif

#endif /* BSP_CLOCK_H */
