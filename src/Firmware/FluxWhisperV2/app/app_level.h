#ifndef APP_LEVEL_H
#define APP_LEVEL_H

#include "bsp_gpio.h"
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    SENSE_SRC_ALL   = 0,
    SENSE_SRC_VTREF = 1,
    SENSE_SRC_SWDIO = 2,
    SENSE_SRC_RX    = 3
} app_sense_src_t;

typedef enum {
    SENSE_SUGGEST_NONE = 0,
    SENSE_SUGGEST_1V8,
    SENSE_SUGGEST_3V3,
    SENSE_SUGGEST_5V0,
    SENSE_SUGGEST_INVALID,
    SENSE_SUGGEST_CONFLICT
} app_sense_suggest_t;

typedef struct {
    uint32_t            vport_mv;
    uint32_t            vtref_mv;
    uint32_t            swdio_mv;
    uint32_t            uart_rx_mv;
    app_sense_suggest_t suggested;
    const char         *picked_src;
    uint32_t            picked_mv;
} app_sense_result_t;

typedef enum {
    LEVEL_OK = 0,
    LEVEL_ERR_SW_NOT_AUTO,
    LEVEL_ERR_SW_TRANSITION,
    LEVEL_ERR_NO_RAIL,
    LEVEL_ERR_VPORT_RANGE,
    LEVEL_ERR_NO_TARGET,
    LEVEL_ERR_INVALID_TARGET,
    LEVEL_ERR_CONFLICT_TARGET,
    LEVEL_ERR_VTREF_FAULT
} app_level_err_t;

void app_level_init(void);
void app_level_poll(void);

/* Status getters */
bsp_sw2_pos_t app_level_get_sw_pos(void);
bsp_rail_t    app_level_get_active_rail(void);
uint32_t      app_level_get_vport_mv(void);
uint32_t      app_level_get_vtref_mv(void);
bool          app_level_get_oe(void);

bool app_level_has_vport_fault(void);
bool app_level_has_vtref_fault(void);
bool app_level_has_invalid_sense_fault(void);
bool app_level_has_manual_mismatch(void);
bool app_level_has_any_fault(void);
void app_level_clear_faults(void);

/* Command handlers */
app_level_err_t app_level_set_oe(bool enable);
app_level_err_t app_level_set_auto_rail(bsp_rail_t rail);
void            app_level_sense(app_sense_src_t src, app_sense_result_t *out);
app_level_err_t app_level_auto(app_sense_src_t src, bool enable_oe, app_sense_result_t *out);
void            app_level_set_vtref_guard(bool enable);
bool            app_level_get_vtref_guard(void);

/* String helpers */
const char *app_level_sw_str(bsp_sw2_pos_t pos);
const char *app_level_rail_str(bsp_rail_t rail);
const char *app_level_suggest_str(app_sense_suggest_t s);

#ifdef __cplusplus
}
#endif

#endif /* APP_LEVEL_H */
