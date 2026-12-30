#include "bsp_sram_ext.h"
#include "at32f435_437.h"

/*
 * Configure AT32F435 USD->EOPB0[2:0] = 000b (FLASH_EOPB0_SRAM_512K)
 * to reallocate on-chip memory to 512 KB SRAM + 128 KB Zero-Wait Flash.
 * Called early from SystemInit() while running on HICK (8 MHz).
 */
void bsp_sram_extend_512k(void)
{
    uint16_t eopb0 = USD->eopb0;

    if ((eopb0 & 0x0007U) != (uint16_t)FLASH_EOPB0_SRAM_512K) {
        flash_status_type st;

        flash_unlock();
        st = flash_user_system_data_erase();
        if (st == FLASH_OPERATE_DONE) {
            st = flash_eopb0_config(FLASH_EOPB0_SRAM_512K);
        }
        flash_lock();

        if (st == FLASH_OPERATE_DONE) {
            __DSB();
            NVIC_SystemReset();
            while (1) {
            }
        }
    }
}

uint16_t bsp_sram_get_size_kb(void)
{
    switch (USD->eopb0 & 0x0007U) {
        case FLASH_EOPB0_SRAM_512K: return 512U;
        case FLASH_EOPB0_SRAM_448K: return 448U;
        case FLASH_EOPB0_SRAM_384K: return 384U;
        case FLASH_EOPB0_SRAM_320K: return 320U;
        case FLASH_EOPB0_SRAM_256K: return 256U;
        case FLASH_EOPB0_SRAM_192K: return 192U;
        case FLASH_EOPB0_SRAM_128K: return 128U;
        default:                    return 384U;
    }
}

bool bsp_sram_self_test(volatile uint32_t *buf, uint32_t word_count)
{
    if (!buf || word_count < 4U) {
        return false;
    }

    const uint32_t indices[4] = {0U, 1U, word_count / 2U, word_count - 1U};
    const uint32_t patterns[2] = {0xA5A55A5AU, 0x5A5AA5A5U};

    for (uint32_t p = 0; p < 2U; p++) {
        for (uint32_t i = 0; i < 4U; i++) {
            buf[indices[i]] = patterns[p] ^ (indices[i] * 0x01010101U);
        }
        __DSB();
        for (uint32_t i = 0; i < 4U; i++) {
            uint32_t expected = patterns[p] ^ (indices[i] * 0x01010101U);
            if (buf[indices[i]] != expected) {
                return false;
            }
        }
    }

    for (uint32_t i = 0; i < 4U; i++) {
        buf[indices[i]] = 0U;
    }
    return true;
}
