#ifndef APP_CMD_H
#define APP_CMD_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FW_VERSION_STR  "2.0.0"

void app_cmd_init(void);
void app_cmd_poll(void);

/* Agent lease safety watchdog */
void     app_lease_poll(void);
uint32_t app_lease_get_sec(void);
uint32_t app_lease_get_remaining_ms(void);
bool     app_lease_was_expired(void);

#ifdef __cplusplus
}
#endif

#endif /* APP_CMD_H */
