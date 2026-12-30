#ifndef BSP_FLASH_H
#define BSP_FLASH_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BSP_FLASH_CFG_ADDR   0x0803F000U
#define SYS_CFG_MAGIC        0x46575632U  /* "FWV2" */
#define SYS_CFG_VERSION      3U

/* Power ADC channel calibration indices */
enum {
    CAL_CH_VOUT1 = 0,
    CAL_CH_I1    = 1,
    CAL_CH_VIN1  = 2,
    CAL_CH_VOUT2 = 3,
    CAL_CH_I2    = 4,
    CAL_CH_VIN2  = 5,
    CAL_CH_COUNT = 6
};

typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t size;

    /* 6-channel linear-region offset (LSB) & gain multiplier (default 0, 1.0f) */
    int16_t  cal_offset_lsb[CAL_CH_COUNT];
    float    cal_gain[CAL_CH_COUNT];

    /* Single-supply INA241A3 V_OL rail-floor deadband threshold (LSB, 0=disabled).
     * Used when ina_ref1_mv == 0 (REF1=REF2=GND) so samples <= i_floor_lsb clamp to 0 mA. */
    uint16_t i_floor_lsb[2];

    /* INA241A3 REF1 pin voltage in mV (REF2 is always GND; midpoint V_zero = ina_ref1_mv / 2).
     * 0 = Rev1 PCB (REF1=GND); 1800 = Rev2 PCB (REF1=1.8V -> V_zero=0.9V, eliminates V_OL deadband). */
    uint16_t ina_ref1_mv;
    uint16_t reserved_pad;

    /* CH1/CH2 software protection defaults */
    uint32_t ocp_ma[2];
    uint32_t ovp_mv[2];
    uint16_t blank_ms[2];

    /* VTref hot-plug guard switch (default 1 = enabled) */
    uint8_t  vtref_guard_en;
    uint8_t  reserved[3];

    uint32_t crc32;
} sys_cfg_t;

extern sys_cfg_t g_sys_cfg;

void bsp_flash_cfg_set_defaults(sys_cfg_t *cfg);
bool bsp_flash_cfg_load(void);
bool bsp_flash_cfg_save(void);
bool bsp_flash_cfg_reset(void);

#ifdef __cplusplus
}
#endif

#endif /* BSP_FLASH_H */
