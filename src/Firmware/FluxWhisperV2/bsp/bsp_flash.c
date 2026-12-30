#include "bsp_flash.h"
#include "at32f435_437.h"
#include <stddef.h>
#include <string.h>

sys_cfg_t g_sys_cfg;

static uint32_t crc32_compute(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint32_t)data[i];
        for (int b = 0; b < 8; b++) {
            if (crc & 1U) {
                crc = (crc >> 1) ^ 0xEDB88320U;
            } else {
                crc >>= 1;
            }
        }
    }
    return ~crc;
}

void bsp_flash_cfg_set_defaults(sys_cfg_t *cfg)
{
    if (!cfg) {
        return;
    }
    memset(cfg, 0, sizeof(*cfg));
    cfg->magic   = SYS_CFG_MAGIC;
    cfg->version = SYS_CFG_VERSION;
    cfg->size    = (uint16_t)sizeof(sys_cfg_t);

    for (int i = 0; i < CAL_CH_COUNT; i++) {
        cfg->cal_offset_lsb[i] = 0;
        cfg->cal_gain[i]       = 1.0f;
    }

    cfg->i_floor_lsb[0] = 0U;
    cfg->i_floor_lsb[1] = 0U;
    cfg->ina_ref1_mv    = 0U;
    cfg->reserved_pad   = 0U;

    cfg->ocp_ma[0]   = 10000U;
    cfg->ocp_ma[1]   = 10000U;
    cfg->ovp_mv[0]   = 55000U;
    cfg->ovp_mv[1]   = 55000U;
    cfg->blank_ms[0] = 5U;
    cfg->blank_ms[1] = 5U;

    cfg->vtref_guard_en = 1U;
    cfg->crc32 = crc32_compute((const uint8_t *)cfg, offsetof(sys_cfg_t, crc32));
}

bool bsp_flash_cfg_load(void)
{
    sys_cfg_t tmp;
    memcpy(&tmp, (const void *)BSP_FLASH_CFG_ADDR, sizeof(sys_cfg_t));

    if (tmp.magic == SYS_CFG_MAGIC &&
        tmp.version == SYS_CFG_VERSION &&
        tmp.size == (uint16_t)sizeof(sys_cfg_t)) {
        uint32_t expected = crc32_compute((const uint8_t *)&tmp, offsetof(sys_cfg_t, crc32));
        if (expected == tmp.crc32) {
            /* Sanity clamp gains */
            for (int i = 0; i < CAL_CH_COUNT; i++) {
                if (!(tmp.cal_gain[i] >= 0.5f && tmp.cal_gain[i] <= 2.0f)) {
                    tmp.cal_gain[i] = 1.0f;
                }
            }
            g_sys_cfg = tmp;
            return true;
        }
    }

    bsp_flash_cfg_set_defaults(&g_sys_cfg);
    return false;
}

bool bsp_flash_cfg_save(void)
{
    g_sys_cfg.magic   = SYS_CFG_MAGIC;
    g_sys_cfg.version = SYS_CFG_VERSION;
    g_sys_cfg.size    = (uint16_t)sizeof(sys_cfg_t);
    g_sys_cfg.crc32   = crc32_compute((const uint8_t *)&g_sys_cfg, offsetof(sys_cfg_t, crc32));

    uint32_t words[(sizeof(sys_cfg_t) + 3U) / 4U];
    memset(words, 0xFF, sizeof(words));
    memcpy(words, &g_sys_cfg, sizeof(sys_cfg_t));

    __disable_irq();
    flash_unlock();
    flash_flag_clear(FLASH_BANK1_ODF_FLAG | FLASH_BANK1_PRGMERR_FLAG | FLASH_BANK1_EPPERR_FLAG);

    flash_status_type st = flash_sector_erase(BSP_FLASH_CFG_ADDR);
    if (st == FLASH_OPERATE_DONE) {
        uint32_t addr = BSP_FLASH_CFG_ADDR;
        for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
            st = flash_word_program(addr, words[i]);
            if (st != FLASH_OPERATE_DONE) {
                break;
            }
            addr += 4U;
        }
    }

    flash_lock();
    __enable_irq();

    if (st != FLASH_OPERATE_DONE) {
        return false;
    }

    /* Verify read-back */
    return (memcmp((const void *)BSP_FLASH_CFG_ADDR, &g_sys_cfg, sizeof(sys_cfg_t)) == 0);
}

bool bsp_flash_cfg_reset(void)
{
    bsp_flash_cfg_set_defaults(&g_sys_cfg);
    return bsp_flash_cfg_save();
}
