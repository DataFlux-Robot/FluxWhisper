#ifndef BSP_SRAM_EXT_H
#define BSP_SRAM_EXT_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void bsp_sram_extend_512k(void);
uint16_t bsp_sram_get_size_kb(void);
bool bsp_sram_self_test(volatile uint32_t *buf, uint32_t word_count);

#ifdef __cplusplus
}
#endif

#endif /* BSP_SRAM_EXT_H */
