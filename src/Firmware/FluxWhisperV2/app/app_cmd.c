#include "app_cmd.h"
#include "app_energy.h"
#include "app_level.h"
#include "app_power.h"
#include "app_wave.h"
#include "bsp_adc_sync.h"
#include "bsp_clock.h"
#include "bsp_flash.h"
#include "bsp_gpio.h"
#include "bsp_sram_ext.h"
#include "bsp_uart.h"

#include <ctype.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#define CMD_LINE_MAX   256U
#define CMD_TX_BUF_MAX 4096U
#define CMD_MAX_KV     12U

typedef struct {
    char *key;
    char *val;
} cmd_kv_t;

static char     s_line_buf[CMD_LINE_MAX];
static uint32_t s_line_len = 0;
static bool     s_prev_was_cr = false;
static char     s_tx_buf[CMD_TX_BUF_MAX];

/* Agent lease watchdog */
static uint32_t s_lease_sec = 0;
static uint32_t s_lease_last_ms = 0;
static bool     s_lease_expired = false;

static void str_tolower(char *s)
{
    while (*s) {
        *s = (char)tolower((unsigned char)*s);
        s++;
    }
}

static bool streq(const char *a, const char *b)
{
    return (a && b && strcmp(a, b) == 0);
}

static const char *kv_find(const cmd_kv_t *kvs, uint32_t count, const char *key)
{
    for (uint32_t i = 0; i < count; i++) {
        if (streq(kvs[i].key, key)) {
            return kvs[i].val;
        }
    }
    return NULL;
}

static bool parse_u32(const char *s, uint32_t *out)
{
    if (!s || !*s) return false;
    char *end = NULL;
    if (*s == '-') return false;
    unsigned long v = strtoul(s, &end, 10);
    if (end == s || *end != '\0') return false;
    *out = (uint32_t)v;
    return true;
}

static bool parse_i32(const char *s, int32_t *out)
{
    if (!s || !*s) return false;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (end == s || *end != '\0') return false;
    *out = (int32_t)v;
    return true;
}

static bool parse_float(const char *s, float *out)
{
    if (!s || !*s) return false;
    char *end = NULL;
    float v = strtof(s, &end);
    if (end == s || *end != '\0') return false;
    *out = v;
    return true;
}

static bool parse_bool01(const char *s, bool *out)
{
    if (!s) return false;
    if (streq(s, "1") || streq(s, "on") || streq(s, "true")) {
        *out = true;
        return true;
    }
    if (streq(s, "0") || streq(s, "off") || streq(s, "false")) {
        *out = false;
        return true;
    }
    return false;
}

static void send_json_line(const char *line, uint32_t len)
{
    /* Wait briefly if a previous short JSON response is still draining */
    uint32_t start = bsp_millis();
    while (bsp_uart7_tx_busy() && (uint32_t)(bsp_millis() - start) < 50U) {
    }
    if (!bsp_uart7_tx_dma_start((const uint8_t *)line, len, NULL)) {
        bsp_uart7_tx_blocking((const uint8_t *)line, len);
    }
}

static void reply_ok(const char *cmd, const char *data_fmt, ...)
{
    int n = snprintf(s_tx_buf, sizeof(s_tx_buf), "{\"ok\":true,\"cmd\":\"%s\",\"data\":{", cmd);
    if (n < 0 || (size_t)n >= sizeof(s_tx_buf) - 8U) {
        return;
    }
    va_list args;
    va_start(args, data_fmt);
    int m = vsnprintf(s_tx_buf + n, sizeof(s_tx_buf) - (size_t)n - 4U, data_fmt, args);
    va_end(args);

    if (m < 0) m = 0;
    size_t pos = (size_t)n + (size_t)m;
    if (pos >= sizeof(s_tx_buf) - 4U) {
        pos = sizeof(s_tx_buf) - 4U;
    }
    s_tx_buf[pos++] = '}';
    s_tx_buf[pos++] = '}';
    s_tx_buf[pos++] = '\n';
    s_tx_buf[pos]   = '\0';

    send_json_line(s_tx_buf, (uint32_t)pos);
}

static void reply_err(const char *cmd, const char *err, const char *msg, const char *hint)
{
    int n = snprintf(s_tx_buf, sizeof(s_tx_buf),
                     "{\"ok\":false,\"cmd\":\"%s\",\"err\":\"%s\",\"msg\":\"%s\",\"hint\":\"%s\"}\n",
                     cmd ? cmd : "", err ? err : "ERROR",
                     msg ? msg : "Command failed",
                     hint ? hint : "Run sys.help for valid syntax");
    if (n > 0) {
        if ((size_t)n >= sizeof(s_tx_buf)) {
            n = (int)sizeof(s_tx_buf) - 1;
            s_tx_buf[n - 1] = '\n';
        }
        send_json_line(s_tx_buf, (uint32_t)n);
    }
}

/* ==================== Individual Command Handlers ==================== */

static void handle_sys_ping(void)
{
    reply_ok("sys.ping", "\"pong\":true,\"uptime_ms\":%lu", (unsigned long)bsp_millis());
}

static void handle_sys_info(void)
{
    char uid[32];
    bsp_get_uid_hex(uid, sizeof(uid));
    int32_t temp_dc = bsp_adc_sync_get_mcu_temp_decidegc();
    int32_t t_whole = temp_dc / 10;
    int32_t t_frac  = temp_dc >= 0 ? (temp_dc % 10) : ((-temp_dc) % 10);

    reply_ok("sys.info",
             "\"fw_ver\":\"%s\",\"uid\":\"%s\",\"sram_kb\":%u,\"vref_mv\":%lu,"
             "\"mcu_temp_c\":%ld.%ld,\"wave_max_samples\":%lu,\"wdt_reset\":%s",
             FW_VERSION_STR, uid, (unsigned)bsp_sram_get_size_kb(),
             (unsigned long)bsp_adc_sync_get_vref_mv(),
             (long)t_whole, (long)t_frac,
             (unsigned long)WAVE_BUF_WORDS,
             bsp_was_wdt_reset() ? "true" : "false");
}

typedef struct {
    const char *domain;
    const char *entry;
} help_entry_t;

static const help_entry_t s_help_table[] = {
    {"sys",   "{\"cmd\":\"sys.ping\",\"params\":\"none\"}"},
    {"sys",   "{\"cmd\":\"sys.info\",\"params\":\"none\"}"},
    {"sys",   "{\"cmd\":\"sys.help\",\"params\":\"[domain=sys|oe|level|pwr|meas|wave|cfg]\"}"},
    {"sys",   "{\"cmd\":\"sys.status\",\"params\":\"none\"}"},
    {"sys",   "{\"cmd\":\"sys.lease\",\"params\":\"sec=<0..3600>\"}"},
    {"oe",    "{\"cmd\":\"oe.set\",\"params\":\"state=<on|off>\"}"},
    {"level", "{\"cmd\":\"level.sense\",\"params\":\"none\"}"},
    {"level", "{\"cmd\":\"level.auto\",\"params\":\"[src=all|vtref|swdio|rx] [oe=off|on]\"}"},
    {"level", "{\"cmd\":\"level.set\",\"params\":\"rail=<1v8|3v3|5v0|off>\"}"},
    {"level", "{\"cmd\":\"level.guard\",\"params\":\"vtref=<on|off>\"}"},
    {"pwr",   "{\"cmd\":\"pwr.set\",\"params\":\"ch=<1|2> state=<on|off> [force=0|1]\"}"},
    {"pwr",   "{\"cmd\":\"pwr.cycle\",\"params\":\"ch=<1|2> off_ms=<10..60000> [wait_drop=0|1] [force=0|1]\"}"},
    {"pwr",   "{\"cmd\":\"pwr.prot\",\"params\":\"ch=<1|2> [ocp_ma=10000] [ovp_mv=55000] [blank_ms=5]\"}"},
    {"pwr",   "{\"cmd\":\"pwr.clear\",\"params\":\"ch=<1|2|all>\"}"},
    {"meas",  "{\"cmd\":\"meas.get\",\"params\":\"[ch=1|2|all]\"}"},
    {"meas",  "{\"cmd\":\"meas.energy\",\"params\":\"[ch=1|2|all] [reset=0|1]\"}"},
    {"wave",  "{\"cmd\":\"wave.capture\",\"params\":\"ch=<1|2|both> [rate=10000] [samples=10000] [pre=20] [trig=manual|on1|off1|on2|off2] [vin=0|1]\"}"},
    {"wave",  "{\"cmd\":\"wave.status\",\"params\":\"none\"}"},
    {"wave",  "{\"cmd\":\"wave.stats\",\"params\":\"none\"}"},
    {"wave",  "{\"cmd\":\"wave.read\",\"params\":\"none\"}"},
    {"wave",  "{\"cmd\":\"wave.abort\",\"params\":\"none\"}"},
    {"cfg",   "{\"cmd\":\"cfg.cal\",\"params\":\"[ch=vout1|i1|vin1|vout2|i2|vin2] [offset=<int>] [gain=<0.5..2.0>] [floor=<0..100>]\"}"},
    {"cfg",   "{\"cmd\":\"cfg.ina\",\"params\":\"[ref1_mv=<0..3300>] [save=1|0]\"}"},
    {"cfg",   "{\"cmd\":\"cfg.zero\",\"params\":\"[ch=1|2|all] [margin=2] [save=1|0]\"}"},
    {"cfg",   "{\"cmd\":\"cfg.save\",\"params\":\"none\"}"},
    {"cfg",   "{\"cmd\":\"cfg.reset\",\"params\":\"none\"}"}
};

static void handle_sys_help(const cmd_kv_t *kvs, uint32_t nkv)
{
    const char *dom = kv_find(kvs, nkv, "domain");
    size_t pos = 0;
    pos += (size_t)snprintf(s_tx_buf + pos, sizeof(s_tx_buf) - pos,
                            "{\"ok\":true,\"cmd\":\"sys.help\",\"data\":{\"commands\":[");
    bool first = true;
    uint32_t count = 0;
    for (size_t i = 0; i < sizeof(s_help_table) / sizeof(s_help_table[0]); i++) {
        if (dom && !streq(dom, s_help_table[i].domain)) {
            continue;
        }
        if (!first && pos < sizeof(s_tx_buf) - 16U) {
            s_tx_buf[pos++] = ',';
        }
        int added = snprintf(s_tx_buf + pos, sizeof(s_tx_buf) - pos - 16U, "%s", s_help_table[i].entry);
        if (added > 0) {
            pos += (size_t)added;
        }
        first = false;
        count++;
    }
    if (dom && count == 0U) {
        reply_err("sys.help", "INVALID_DOMAIN", "Unknown command domain",
                  "Use domain=sys|oe|level|pwr|meas|wave|cfg");
        return;
    }
    pos += (size_t)snprintf(s_tx_buf + pos, sizeof(s_tx_buf) - pos, "]}}\n");
    send_json_line(s_tx_buf, (uint32_t)pos);
}

static void handle_sys_status(void)
{
    app_pwr_meas_t m1, m2;
    app_power_get_meas(1U, &m1);
    app_power_get_meas(2U, &m2);
    app_wave_info_t wi;
    app_wave_get_info(&wi);

    char faults[160];
    size_t fp = 0;
    faults[fp++] = '[';
    bool ff = true;
    #define APPEND_FAULT(name) do { \
        if (!ff && fp < sizeof(faults) - 24U) faults[fp++] = ','; \
        fp += (size_t)snprintf(faults + fp, sizeof(faults) - fp - 4U, "\"%s\"", name); \
        ff = false; \
    } while (0)

    if (app_level_has_vport_fault())         APPEND_FAULT("vport_mismatch");
    if (app_level_has_vtref_fault())         APPEND_FAULT("vtref_changed");
    if (app_level_has_invalid_sense_fault()) APPEND_FAULT("sense_invalid");
    if (app_level_has_manual_mismatch())     APPEND_FAULT("level_mismatch");
    if (m1.fault == PWR_FAULT_OCP)           APPEND_FAULT("ch1_ocp");
    if (m1.fault == PWR_FAULT_OVP)           APPEND_FAULT("ch1_ovp");
    if (m2.fault == PWR_FAULT_OCP)           APPEND_FAULT("ch2_ocp");
    if (m2.fault == PWR_FAULT_OVP)           APPEND_FAULT("ch2_ovp");
    if (s_lease_expired)                     APPEND_FAULT("lease_expired");
    #undef APPEND_FAULT
    faults[fp++] = ']';
    faults[fp] = '\0';

    reply_ok("sys.status",
             "\"sw_pos\":\"%s\",\"rail\":\"%s\",\"vport_mv\":%lu,\"oe\":%s,"
             "\"vtref_mv\":%lu,\"vtref_guard\":%s,\"d6\":%s,"
             "\"ch1\":{\"state\":\"%s\",\"vin_mv\":%ld,\"vout_mv\":%ld,\"i_ma\":%ld,\"p_mw\":%lu,\"backpower\":%s,\"fault\":\"%s\"},"
             "\"ch2\":{\"state\":\"%s\",\"vin_mv\":%ld,\"vout_mv\":%ld,\"i_ma\":%ld,\"p_mw\":%lu,\"backpower\":%s,\"fault\":\"%s\"},"
             "\"faults\":%s,\"wave_state\":\"%s\",\"key1\":%u",
             app_level_sw_str(app_level_get_sw_pos()),
             app_level_rail_str(app_level_get_active_rail()),
             (unsigned long)app_level_get_vport_mv(),
             app_level_get_oe() ? "true" : "false",
             (unsigned long)app_level_get_vtref_mv(),
             app_level_get_vtref_guard() ? "true" : "false",
             bsp_led_d6_get() ? "true" : "false",
             m1.enabled ? "on" : "off", (long)m1.vin_mv, (long)m1.vout_mv, (long)m1.i_ma,
             (unsigned long)m1.p_mw, m1.backpower ? "true" : "false", app_power_fault_str(m1.fault),
             m2.enabled ? "on" : "off", (long)m2.vin_mv, (long)m2.vout_mv, (long)m2.i_ma,
             (unsigned long)m2.p_mw, m2.backpower ? "true" : "false", app_power_fault_str(m2.fault),
             faults, app_wave_state_str(wi.state),
             (unsigned)bsp_key1_raw_level());
}

static void handle_sys_lease(const cmd_kv_t *kvs, uint32_t nkv)
{
    const char *sec_s = kv_find(kvs, nkv, "sec");
    if (sec_s) {
        uint32_t sec = 0;
        if (!parse_u32(sec_s, &sec) || sec > 3600U) {
            reply_err("sys.lease", "INVALID_PARAM", "sec must be 0..3600",
                      "Use sys.lease sec=0 to disable or sec=30 for 30s lease");
            return;
        }
        s_lease_sec = sec;
        s_lease_last_ms = bsp_millis();
        s_lease_expired = false;
    }
    reply_ok("sys.lease", "\"lease_sec\":%lu,\"remaining_ms\":%lu",
             (unsigned long)s_lease_sec, (unsigned long)app_lease_get_remaining_ms());
}

static void handle_oe_set(const cmd_kv_t *kvs, uint32_t nkv)
{
    const char *st_s = kv_find(kvs, nkv, "state");
    bool enable = false;
    if (!parse_bool01(st_s, &enable)) {
        reply_err("oe.set", "INVALID_PARAM", "Missing or invalid state parameter",
                  "Use oe.set state=on or oe.set state=off");
        return;
    }

    app_level_err_t err = app_level_set_oe(enable);
    if (err == LEVEL_OK) {
        reply_ok("oe.set", "\"oe\":%s,\"vport_mv\":%lu,\"rail\":\"%s\"",
                 app_level_get_oe() ? "true" : "false",
                 (unsigned long)app_level_get_vport_mv(),
                 app_level_rail_str(app_level_get_active_rail()));
        return;
    }

    switch (err) {
        case LEVEL_ERR_SW_TRANSITION:
            reply_err("oe.set", "SW_TRANSITION", "SW2 selector is in transition state",
                      "Move SW2 firmly to 1v8, 3v3, 5v0, or auto");
            break;
        case LEVEL_ERR_NO_RAIL:
            reply_err("oe.set", "NO_ACTIVE_RAIL", "No output voltage rail is active in AUTO mode",
                      "Run level.auto or level.set rail=<1v8|3v3|5v0> before enabling OE");
            break;
        case LEVEL_ERR_VPORT_RANGE:
            reply_err("oe.set", "VPORT_OUT_OF_RANGE", "Measured VCC_PORT is outside +-15% window",
                      "Check SW2 position and VCC_PORT voltage via sys.status");
            break;
        case LEVEL_ERR_VTREF_FAULT:
            reply_err("oe.set", "VTREF_MISMATCH", "Target VTref does not match active VCC_PORT rail",
                      "Switch rail to match VTref or run level.auto");
            break;
        default:
            reply_err("oe.set", "OE_INTERLOCK", "OE interlock prevented enabling output",
                      "Inspect sys.status for active level faults");
            break;
    }
}

static void handle_level_sense(void)
{
    app_sense_result_t res;
    app_level_sense(SENSE_SRC_ALL, &res);

    reply_ok("level.sense",
             "\"vport_mv\":%lu,\"vtref_mv\":%lu,\"swdio_mv\":%lu,\"uart_rx_mv\":%lu,\"suggested_rail\":\"%s\"",
             (unsigned long)res.vport_mv,
             (unsigned long)res.vtref_mv,
             (unsigned long)res.swdio_mv,
             (unsigned long)res.uart_rx_mv,
             app_level_suggest_str(res.suggested));
}

static void handle_level_auto(const cmd_kv_t *kvs, uint32_t nkv)
{
    app_sense_src_t src = SENSE_SRC_ALL;
    const char *src_s = kv_find(kvs, nkv, "src");
    if (src_s) {
        if (streq(src_s, "all"))        src = SENSE_SRC_ALL;
        else if (streq(src_s, "vtref")) src = SENSE_SRC_VTREF;
        else if (streq(src_s, "swdio")) src = SENSE_SRC_SWDIO;
        else if (streq(src_s, "rx"))    src = SENSE_SRC_RX;
        else {
            reply_err("level.auto", "INVALID_PARAM", "Invalid src value",
                      "Use src=all|vtref|swdio|rx");
            return;
        }
    }

    bool enable_oe = false;
    const char *oe_s = kv_find(kvs, nkv, "oe");
    if (oe_s && !parse_bool01(oe_s, &enable_oe)) {
        reply_err("level.auto", "INVALID_PARAM", "Invalid oe value",
                  "Use oe=off or oe=on");
        return;
    }

    app_sense_result_t res;
    app_level_err_t err = app_level_auto(src, enable_oe, &res);
    if (err == LEVEL_OK) {
        reply_ok("level.auto",
                 "\"src\":\"%s\",\"measured_mv\":%lu,\"rail\":\"%s\",\"vport_mv\":%lu,\"oe\":%s",
                 res.picked_src, (unsigned long)res.picked_mv,
                 app_level_rail_str(app_level_get_active_rail()),
                 (unsigned long)app_level_get_vport_mv(),
                 app_level_get_oe() ? "true" : "false");
        return;
    }

    switch (err) {
        case LEVEL_ERR_SW_NOT_AUTO:
            reply_err("level.auto", "SW_NOT_AUTO", "SW2 is not in AUTO position",
                      "Switch SW2 to AUTO position to use level.auto");
            break;
        case LEVEL_ERR_NO_TARGET:
            reply_err("level.auto", "NO_TARGET_DETECTED", "No target voltage >= 1.20V detected",
                      "Power on the target board or specify rail manually with level.set");
            break;
        case LEVEL_ERR_INVALID_TARGET:
            reply_err("level.auto", "INVALID_TARGET_VOLTAGE", "Sensed voltage falls in deadband or > 5.6V",
                      "Run level.sense to inspect raw voltages and verify target wiring");
            break;
        case LEVEL_ERR_CONFLICT_TARGET:
            reply_err("level.auto", "SENSE_CONFLICT", "SWDIO and UART_RX sensed conflicting voltage rails",
                      "Connect VTref or specify explicit src=swdio or src=rx");
            break;
        case LEVEL_ERR_VPORT_RANGE:
            reply_err("level.auto", "VPORT_OUT_OF_RANGE", "VCC_PORT failed to reach target rail window",
                      "Check board power rails and load on VCC_PORT");
            break;
        default:
            reply_err("level.auto", "LEVEL_AUTO_FAIL", "Auto level configuration failed",
                      "Run level.sense and sys.status to diagnose");
            break;
    }
}

static void handle_level_set(const cmd_kv_t *kvs, uint32_t nkv)
{
    const char *rail_s = kv_find(kvs, nkv, "rail");
    bsp_rail_t rail;
    if (streq(rail_s, "1v8"))      rail = BSP_RAIL_1V8;
    else if (streq(rail_s, "3v3")) rail = BSP_RAIL_3V3;
    else if (streq(rail_s, "5v0")) rail = BSP_RAIL_5V0;
    else if (streq(rail_s, "off")) rail = BSP_RAIL_OFF;
    else {
        reply_err("level.set", "INVALID_PARAM", "Missing or invalid rail parameter",
                  "Use level.set rail=<1v8|3v3|5v0|off>");
        return;
    }

    app_level_err_t err = app_level_set_auto_rail(rail);
    if (err == LEVEL_OK) {
        reply_ok("level.set", "\"rail\":\"%s\",\"vport_mv\":%lu,\"oe\":%s",
                 app_level_rail_str(app_level_get_active_rail()),
                 (unsigned long)app_level_get_vport_mv(),
                 app_level_get_oe() ? "true" : "false");
    } else if (err == LEVEL_ERR_SW_NOT_AUTO) {
        char msg[64];
        snprintf(msg, sizeof(msg), "SW2 is in manual %s position",
                 app_level_sw_str(app_level_get_sw_pos()));
        reply_err("level.set", "SW_NOT_AUTO", msg,
                  "Switch SW2 to AUTO or use current manual rail");
    } else {
        reply_err("level.set", "VPORT_OUT_OF_RANGE", "VCC_PORT did not settle inside target rail window",
                  "Check for short or external back-feeding on VCC_PORT");
    }
}

static void handle_level_guard(const cmd_kv_t *kvs, uint32_t nkv)
{
    const char *vt_s = kv_find(kvs, nkv, "vtref");
    if (vt_s) {
        bool en = true;
        if (!parse_bool01(vt_s, &en)) {
            reply_err("level.guard", "INVALID_PARAM", "Invalid vtref value",
                      "Use level.guard vtref=on or level.guard vtref=off");
            return;
        }
        app_level_set_vtref_guard(en);
    }
    reply_ok("level.guard", "\"vtref_guard\":%s", app_level_get_vtref_guard() ? "true" : "false");
}

static void handle_pwr_set(const cmd_kv_t *kvs, uint32_t nkv)
{
    uint32_t ch = 0;
    bool state = false;
    bool force = false;

    if (!parse_u32(kv_find(kvs, nkv, "ch"), &ch) || (ch != 1U && ch != 2U)) {
        reply_err("pwr.set", "INVALID_PARAM", "Missing or invalid ch parameter",
                  "Use ch=1 or ch=2");
        return;
    }
    if (!parse_bool01(kv_find(kvs, nkv, "state"), &state)) {
        reply_err("pwr.set", "INVALID_PARAM", "Missing or invalid state parameter",
                  "Use state=on or state=off");
        return;
    }
    const char *f_s = kv_find(kvs, nkv, "force");
    if (f_s && !parse_bool01(f_s, &force)) {
        reply_err("pwr.set", "INVALID_PARAM", "Invalid force parameter",
                  "Use force=0 or force=1");
        return;
    }

    app_pwr_err_t err = app_power_set((uint8_t)ch, state, force);
    if (err == PWR_OK) {
        app_pwr_meas_t m;
        app_power_get_meas((uint8_t)ch, &m);
        reply_ok("pwr.set",
                 "\"ch\":%lu,\"state\":\"%s\",\"vin_mv\":%ld,\"vout_mv\":%ld,\"backpower\":%s,\"d6\":%s",
                 (unsigned long)ch, m.enabled ? "on" : "off",
                 (long)m.vin_mv, (long)m.vout_mv,
                 m.backpower ? "true" : "false",
                 bsp_led_d6_get() ? "true" : "false");
    } else if (err == PWR_ERR_VIN_TOO_LOW) {
        reply_err("pwr.set", "VIN_TOO_LOW", "Input voltage VIN is below 3.5V minimum",
                  "Connect external input power >= 3.5V or pass force=1 for bench testing");
    } else if (err == PWR_ERR_FAULT_LATCHED) {
        reply_err("pwr.set", "FAULT_LATCHED", "Channel OCP/OVP protection fault is latched",
                  "Fix overload condition and run pwr.clear ch=<1|2|all> before re-enabling");
    } else {
        reply_err("pwr.set", "PWR_ERR", "Failed to set power channel", "Check sys.status");
    }
}

static void handle_pwr_cycle(const cmd_kv_t *kvs, uint32_t nkv)
{
    uint32_t ch = 0;
    uint32_t off_ms = 500U;
    bool wait_drop = false;
    bool force = false;

    if (!parse_u32(kv_find(kvs, nkv, "ch"), &ch) || (ch != 1U && ch != 2U)) {
        reply_err("pwr.cycle", "INVALID_PARAM", "Missing or invalid ch parameter",
                  "Use ch=1 or ch=2");
        return;
    }
    const char *off_s = kv_find(kvs, nkv, "off_ms");
    if (!off_s || !parse_u32(off_s, &off_ms) || off_ms < 10U || off_ms > 60000U) {
        reply_err("pwr.cycle", "INVALID_PARAM", "off_ms must be 10..60000",
                  "Example: pwr.cycle ch=1 off_ms=500 wait_drop=1");
        return;
    }
    const char *wd_s = kv_find(kvs, nkv, "wait_drop");
    if (wd_s && !parse_bool01(wd_s, &wait_drop)) {
        reply_err("pwr.cycle", "INVALID_PARAM", "Invalid wait_drop value", "Use wait_drop=0 or 1");
        return;
    }
    const char *f_s = kv_find(kvs, nkv, "force");
    if (f_s && !parse_bool01(f_s, &force)) {
        reply_err("pwr.cycle", "INVALID_PARAM", "Invalid force value", "Use force=0 or 1");
        return;
    }

    app_pwr_err_t err = app_power_cycle((uint8_t)ch, off_ms, wait_drop, force);
    if (err == PWR_OK) {
        reply_ok("pwr.cycle", "\"ch\":%lu,\"status\":\"cycling\",\"off_ms\":%lu,\"wait_drop\":%s",
                 (unsigned long)ch, (unsigned long)off_ms, wait_drop ? "true" : "false");
    } else if (err == PWR_ERR_VIN_TOO_LOW) {
        reply_err("pwr.cycle", "VIN_TOO_LOW", "Input voltage VIN is below 3.5V minimum",
                  "Connect external input power >= 3.5V or pass force=1");
    } else if (err == PWR_ERR_FAULT_LATCHED) {
        reply_err("pwr.cycle", "FAULT_LATCHED", "Channel protection fault is latched",
                  "Run pwr.clear ch=<1|2|all> first");
    } else {
        reply_err("pwr.cycle", "PWR_ERR", "Failed to start power cycle", "Check sys.status");
    }
}

static void handle_pwr_prot(const cmd_kv_t *kvs, uint32_t nkv)
{
    uint32_t ch = 0;
    if (!parse_u32(kv_find(kvs, nkv, "ch"), &ch) || (ch != 1U && ch != 2U)) {
        reply_err("pwr.prot", "INVALID_PARAM", "Missing or invalid ch parameter",
                  "Use ch=1 or ch=2");
        return;
    }
    uint8_t idx = (uint8_t)(ch - 1U);
    uint32_t ocp = g_sys_cfg.ocp_ma[idx];
    uint32_t ovp = g_sys_cfg.ovp_mv[idx];
    uint32_t blk = g_sys_cfg.blank_ms[idx];

    const char *s;
    if ((s = kv_find(kvs, nkv, "ocp_ma")) != NULL && !parse_u32(s, &ocp)) {
        reply_err("pwr.prot", "INVALID_PARAM", "Invalid ocp_ma", "Range 100..13200 mA");
        return;
    }
    if ((s = kv_find(kvs, nkv, "ovp_mv")) != NULL && !parse_u32(s, &ovp)) {
        reply_err("pwr.prot", "INVALID_PARAM", "Invalid ovp_mv", "Range 1000..68000 mV");
        return;
    }
    if ((s = kv_find(kvs, nkv, "blank_ms")) != NULL && !parse_u32(s, &blk)) {
        reply_err("pwr.prot", "INVALID_PARAM", "Invalid blank_ms", "Range 0..5000 ms");
        return;
    }

    if (!app_power_set_prot((uint8_t)ch, ocp, ovp, (uint16_t)blk)) {
        reply_err("pwr.prot", "OUT_OF_RANGE", "Protection parameter out of hardware bounds",
                  "ocp_ma=100..13200, ovp_mv=1000..68000, blank_ms=0..5000");
        return;
    }

    reply_ok("pwr.prot", "\"ch\":%lu,\"ocp_ma\":%lu,\"ovp_mv\":%lu,\"blank_ms\":%u",
             (unsigned long)ch, (unsigned long)g_sys_cfg.ocp_ma[idx],
             (unsigned long)g_sys_cfg.ovp_mv[idx], (unsigned)g_sys_cfg.blank_ms[idx]);
}

static void handle_pwr_clear(const cmd_kv_t *kvs, uint32_t nkv)
{
    const char *ch_s = kv_find(kvs, nkv, "ch");
    uint8_t ch = 0;
    if (!ch_s || streq(ch_s, "all")) {
        ch = 0;
    } else if (streq(ch_s, "1")) {
        ch = 1;
    } else if (streq(ch_s, "2")) {
        ch = 2;
    } else {
        reply_err("pwr.clear", "INVALID_PARAM", "Invalid ch parameter", "Use ch=1, ch=2, or ch=all");
        return;
    }
    app_power_clear_fault(ch);
    if (ch == 0) {
        app_level_clear_faults();
        s_lease_expired = false;
    }
    reply_ok("pwr.clear", "\"cleared\":\"%s\"", ch_s ? ch_s : "all");
}

static void handle_meas_get(const cmd_kv_t *kvs, uint32_t nkv)
{
    const char *ch_s = kv_find(kvs, nkv, "ch");
    if (!ch_s || streq(ch_s, "all")) {
        app_pwr_meas_t m1, m2;
        app_power_get_meas(1U, &m1);
        app_power_get_meas(2U, &m2);
        reply_ok("meas.get",
                 "\"ch1\":{\"state\":\"%s\",\"vin_mv\":%ld,\"vout_mv\":%ld,\"i_ma\":%ld,\"p_mw\":%lu,\"backpower\":%s,\"fault\":\"%s\"},"
                 "\"ch2\":{\"state\":\"%s\",\"vin_mv\":%ld,\"vout_mv\":%ld,\"i_ma\":%ld,\"p_mw\":%lu,\"backpower\":%s,\"fault\":\"%s\"}",
                 m1.enabled ? "on" : "off", (long)m1.vin_mv, (long)m1.vout_mv, (long)m1.i_ma,
                 (unsigned long)m1.p_mw, m1.backpower ? "true" : "false", app_power_fault_str(m1.fault),
                 m2.enabled ? "on" : "off", (long)m2.vin_mv, (long)m2.vout_mv, (long)m2.i_ma,
                 (unsigned long)m2.p_mw, m2.backpower ? "true" : "false", app_power_fault_str(m2.fault));
    } else if (streq(ch_s, "1") || streq(ch_s, "2")) {
        uint8_t ch = streq(ch_s, "1") ? 1U : 2U;
        app_pwr_meas_t m;
        app_power_get_meas(ch, &m);
        reply_ok("meas.get",
                 "\"ch\":%u,\"state\":\"%s\",\"vin_mv\":%ld,\"vout_mv\":%ld,\"i_ma\":%ld,\"p_mw\":%lu,\"backpower\":%s,\"fault\":\"%s\"",
                 (unsigned)ch, m.enabled ? "on" : "off", (long)m.vin_mv, (long)m.vout_mv,
                 (long)m.i_ma, (unsigned long)m.p_mw,
                 m.backpower ? "true" : "false", app_power_fault_str(m.fault));
    } else {
        reply_err("meas.get", "INVALID_PARAM", "Invalid ch parameter", "Use ch=1, ch=2, or ch=all");
    }
}

static void fmt_u64_dec(char *buf, size_t sz, uint64_t val)
{
    char tmp[24];
    size_t n = 0;
    if (val == 0ULL) {
        tmp[n++] = '0';
    } else {
        while (val > 0ULL && n < sizeof(tmp)) {
            tmp[n++] = (char)('0' + (val % 10ULL));
            val /= 10ULL;
        }
    }
    size_t out = 0;
    while (n > 0U && out + 1U < sz) {
        buf[out++] = tmp[--n];
    }
    buf[out] = '\0';
}

static void fmt_u64_fixed4(char *buf, size_t sz, double v)
{
    if (v < 0.0) v = 0.0;
    uint64_t scaled = (uint64_t)(v * 10000.0 + 0.5);
    char int_part[24];
    fmt_u64_dec(int_part, sizeof(int_part), scaled / 10000ULL);
    snprintf(buf, sz, "%s.%04lu", int_part, (unsigned long)(scaled % 10000ULL));
}

static void fmt_f32_fixed5(char *buf, size_t sz, float v)
{
    bool neg = (v < 0.0f);
    if (neg) v = -v;
    uint32_t scaled = (uint32_t)(v * 100000.0f + 0.5f);
    snprintf(buf, sz, "%s%lu.%05lu",
             neg ? "-" : "",
             (unsigned long)(scaled / 100000U),
             (unsigned long)(scaled % 100000U));
}

static void handle_meas_energy(const cmd_kv_t *kvs, uint32_t nkv)
{
    const char *ch_s = kv_find(kvs, nkv, "ch");
    bool do_reset = false;
    const char *rst_s = kv_find(kvs, nkv, "reset");
    if (rst_s && !parse_bool01(rst_s, &do_reset)) {
        reply_err("meas.energy", "INVALID_PARAM", "Invalid reset parameter", "Use reset=0 or reset=1");
        return;
    }

    if (!ch_s || streq(ch_s, "all")) {
        app_energy_stats_t e1, e2;
        app_energy_get(1U, &e1);
        app_energy_get(2U, &e2);
        if (do_reset) app_energy_reset(0U);
        char e1_mwh[32], e1_mah[32], e2_mwh[32], e2_mah[32];
        fmt_u64_fixed4(e1_mwh, sizeof(e1_mwh), e1.energy_mwh);
        fmt_u64_fixed4(e1_mah, sizeof(e1_mah), e1.charge_mah);
        fmt_u64_fixed4(e2_mwh, sizeof(e2_mwh), e2.energy_mwh);
        fmt_u64_fixed4(e2_mah, sizeof(e2_mah), e2.charge_mah);
        reply_ok("meas.energy",
                 "\"ch1\":{\"energy_mwh\":%s,\"charge_mah\":%s,\"i_peak_ma\":%lu,\"vout_min_mv\":%lu,\"elapsed_ms\":%lu},"
                 "\"ch2\":{\"energy_mwh\":%s,\"charge_mah\":%s,\"i_peak_ma\":%lu,\"vout_min_mv\":%lu,\"elapsed_ms\":%lu},\"reset\":%s",
                 e1_mwh, e1_mah, (unsigned long)e1.i_peak_ma, (unsigned long)e1.vout_min_mv, (unsigned long)e1.elapsed_ms,
                 e2_mwh, e2_mah, (unsigned long)e2.i_peak_ma, (unsigned long)e2.vout_min_mv, (unsigned long)e2.elapsed_ms,
                 do_reset ? "true" : "false");
    } else if (streq(ch_s, "1") || streq(ch_s, "2")) {
        uint8_t ch = streq(ch_s, "1") ? 1U : 2U;
        app_energy_stats_t e;
        app_energy_get(ch, &e);
        if (do_reset) app_energy_reset(ch);
        char e_mwh[32], e_mah[32];
        fmt_u64_fixed4(e_mwh, sizeof(e_mwh), e.energy_mwh);
        fmt_u64_fixed4(e_mah, sizeof(e_mah), e.charge_mah);
        reply_ok("meas.energy",
                 "\"ch\":%u,\"energy_mwh\":%s,\"charge_mah\":%s,\"i_peak_ma\":%lu,\"vout_min_mv\":%lu,\"elapsed_ms\":%lu,\"reset\":%s",
                 (unsigned)ch, e_mwh, e_mah, (unsigned long)e.i_peak_ma,
                 (unsigned long)e.vout_min_mv, (unsigned long)e.elapsed_ms,
                 do_reset ? "true" : "false");
    } else {
        reply_err("meas.energy", "INVALID_PARAM", "Invalid ch parameter", "Use ch=1, ch=2, or ch=all");
    }
}

static void handle_wave_capture(const cmd_kv_t *kvs, uint32_t nkv)
{
    const char *ch_s = kv_find(kvs, nkv, "ch");
    uint8_t ch_mask = 0;
    if (streq(ch_s, "1"))         ch_mask = 0x01U;
    else if (streq(ch_s, "2"))    ch_mask = 0x02U;
    else if (streq(ch_s, "both")) ch_mask = 0x03U;
    else {
        reply_err("wave.capture", "INVALID_PARAM", "Missing or invalid ch parameter",
                  "Use ch=1, ch=2, or ch=both");
        return;
    }

    bool vin = false;
    const char *vin_s = kv_find(kvs, nkv, "vin");
    if (vin_s) {
        if (!parse_bool01(vin_s, &vin)) {
            reply_err("wave.capture", "INVALID_PARAM", "Invalid vin parameter", "Use vin=0 or vin=1");
            return;
        }
    }
    if (vin) ch_mask |= 0x04U;

    uint32_t rate = 10000U;
    const char *rate_s = kv_find(kvs, nkv, "rate");
    if (rate_s && !parse_u32(rate_s, &rate)) {
        reply_err("wave.capture", "INVALID_PARAM", "Invalid rate parameter", "Use rate=1000..100000");
        return;
    }

    uint32_t samples = 10000U;
    const char *samp_s = kv_find(kvs, nkv, "samples");
    if (samp_s && !parse_u32(samp_s, &samples)) {
        reply_err("wave.capture", "INVALID_PARAM", "Invalid samples parameter", "Use integer samples >= 16");
        return;
    }

    uint32_t pre = 20U;
    const char *pre_s = kv_find(kvs, nkv, "pre");
    if (pre_s && (!parse_u32(pre_s, &pre) || pre > 90U)) {
        reply_err("wave.capture", "INVALID_PARAM", "Invalid pre parameter", "Use pre=0..90");
        return;
    }

    app_wave_trig_t trig = WAVE_TRIG_MANUAL;
    const char *trig_s = kv_find(kvs, nkv, "trig");
    if (trig_s) {
        if (streq(trig_s, "manual"))    trig = WAVE_TRIG_MANUAL;
        else if (streq(trig_s, "on1"))  trig = WAVE_TRIG_ON1;
        else if (streq(trig_s, "off1")) trig = WAVE_TRIG_OFF1;
        else if (streq(trig_s, "on2"))  trig = WAVE_TRIG_ON2;
        else if (streq(trig_s, "off2")) trig = WAVE_TRIG_OFF2;
        else {
            reply_err("wave.capture", "INVALID_PARAM", "Invalid trig parameter",
                      "Use trig=manual|on1|off1|on2|off2");
            return;
        }
    }

    const char *ec = NULL, *em = NULL, *eh = NULL;
    if (!app_wave_capture(ch_mask, rate, samples, (uint8_t)pre, trig, &ec, &em, &eh)) {
        reply_err("wave.capture", ec, em, eh);
        return;
    }

    app_wave_info_t wi;
    app_wave_get_info(&wi);
    reply_ok("wave.capture",
             "\"state\":\"%s\",\"est_ms\":%lu,\"rate_hz\":%lu,\"samples\":%lu,\"ch_mask\":%u",
             app_wave_state_str(wi.state), (unsigned long)wi.est_ms,
             (unsigned long)wi.rate_hz, (unsigned long)wi.samples, (unsigned)wi.ch_mask);
}

static void handle_wave_status(void)
{
    app_wave_info_t wi;
    app_wave_get_info(&wi);
    reply_ok("wave.status",
             "\"state\":\"%s\",\"samples\":%lu,\"rate_hz\":%lu,\"fault_during_cap\":%s,\"bin_bytes\":%lu",
             app_wave_state_str(wi.state), (unsigned long)wi.samples,
             (unsigned long)wi.rate_hz, wi.fault_during_cap ? "true" : "false",
             (unsigned long)wi.bin_bytes);
}

static void handle_wave_stats(void)
{
    app_wave_stats_t st;
    if (!app_wave_get_stats(&st)) {
        reply_err("wave.stats", "NO_WAVE_DATA", "No completed waveform capture available",
                  "Run wave.capture and wait until wave.status reports state=done");
        return;
    }

    char euj_str[24];
    fmt_u64_dec(euj_str, sizeof(euj_str), st.energy_uj);
    reply_ok("wave.stats",
             "\"vout_min_mv\":%lu,\"vout_max_mv\":%lu,\"vout_avg_mv\":%lu,"
             "\"i_peak_ma\":%lu,\"i_avg_ma\":%lu,\"p_peak_mw\":%lu,"
             "\"energy_uj\":%s,\"rise_time_us\":%lu",
             (unsigned long)st.vout_min_mv, (unsigned long)st.vout_max_mv, (unsigned long)st.vout_avg_mv,
             (unsigned long)st.i_peak_ma, (unsigned long)st.i_avg_ma, (unsigned long)st.p_peak_mw,
             euj_str, (unsigned long)st.rise_time_us);
}

static void handle_wave_read(void)
{
    uint32_t bin_bytes = 0;
    if (!app_wave_read_start(&bin_bytes)) {
        reply_err("wave.read", "NO_WAVE_DATA", "No completed waveform ready to read",
                  "Wait for wave.status state=done before calling wave.read");
        return;
    }
    /* JSON metadata + binary DMA frame are transmitted by app_wave */
}

static void handle_wave_abort(void)
{
    app_wave_abort();
    reply_ok("wave.abort", "\"state\":\"idle\"");
}

static int cal_name_to_idx(const char *name)
{
    if (!name) return -1;
    if (streq(name, "vout1")) return CAL_CH_VOUT1;
    if (streq(name, "i1"))    return CAL_CH_I1;
    if (streq(name, "vin1"))  return CAL_CH_VIN1;
    if (streq(name, "vout2")) return CAL_CH_VOUT2;
    if (streq(name, "i2"))    return CAL_CH_I2;
    if (streq(name, "vin2"))  return CAL_CH_VIN2;
    return -1;
}

static void handle_cfg_cal(const cmd_kv_t *kvs, uint32_t nkv)
{
    const char *ch_s = kv_find(kvs, nkv, "ch");
    if (!ch_s) {
        char g0[20], g1[20], g2[20], g3[20], g4[20], g5[20];
        fmt_f32_fixed5(g0, sizeof(g0), g_sys_cfg.cal_gain[0]);
        fmt_f32_fixed5(g1, sizeof(g1), g_sys_cfg.cal_gain[1]);
        fmt_f32_fixed5(g2, sizeof(g2), g_sys_cfg.cal_gain[2]);
        fmt_f32_fixed5(g3, sizeof(g3), g_sys_cfg.cal_gain[3]);
        fmt_f32_fixed5(g4, sizeof(g4), g_sys_cfg.cal_gain[4]);
        fmt_f32_fixed5(g5, sizeof(g5), g_sys_cfg.cal_gain[5]);
        reply_ok("cfg.cal",
                 "\"ina_ref1_mv\":%u,"
                 "\"vout1\":{\"offset\":%d,\"gain\":%s},"
                 "\"i1\":{\"offset\":%d,\"gain\":%s,\"floor_lsb\":%u},"
                 "\"vin1\":{\"offset\":%d,\"gain\":%s},"
                 "\"vout2\":{\"offset\":%d,\"gain\":%s},"
                 "\"i2\":{\"offset\":%d,\"gain\":%s,\"floor_lsb\":%u},"
                 "\"vin2\":{\"offset\":%d,\"gain\":%s}",
                 (unsigned)g_sys_cfg.ina_ref1_mv,
                 g_sys_cfg.cal_offset_lsb[0], g0,
                 g_sys_cfg.cal_offset_lsb[1], g1, (unsigned)g_sys_cfg.i_floor_lsb[0],
                 g_sys_cfg.cal_offset_lsb[2], g2,
                 g_sys_cfg.cal_offset_lsb[3], g3,
                 g_sys_cfg.cal_offset_lsb[4], g4, (unsigned)g_sys_cfg.i_floor_lsb[1],
                 g_sys_cfg.cal_offset_lsb[5], g5);
        return;
    }

    int idx = cal_name_to_idx(ch_s);
    if (idx < 0) {
        reply_err("cfg.cal", "INVALID_PARAM", "Unknown calibration channel",
                  "Use ch=vout1|i1|vin1|vout2|i2|vin2");
        return;
    }

    const char *off_s = kv_find(kvs, nkv, "offset");
    if (off_s) {
        int32_t off = 0;
        if (!parse_i32(off_s, &off) || off < -500 || off > 500) {
            reply_err("cfg.cal", "INVALID_PARAM", "offset must be -500..500 LSB", "Example: offset=-2");
            return;
        }
        g_sys_cfg.cal_offset_lsb[idx] = (int16_t)off;
    }

    const char *gain_s = kv_find(kvs, nkv, "gain");
    if (gain_s) {
        float g = 1.0f;
        if (!parse_float(gain_s, &g) || g < 0.5f || g > 2.0f) {
            reply_err("cfg.cal", "INVALID_PARAM", "gain must be 0.5..2.0", "Example: gain=1.0025");
            return;
        }
        g_sys_cfg.cal_gain[idx] = g;
    }

    const char *fl_s = kv_find(kvs, nkv, "floor");
    if (fl_s) {
        uint32_t fl = 0;
        if ((idx != CAL_CH_I1 && idx != CAL_CH_I2) || !parse_u32(fl_s, &fl) || fl > 100U) {
            reply_err("cfg.cal", "INVALID_PARAM", "floor applies only to i1/i2 (0..100 LSB)",
                      "Example: cfg.cal ch=i2 floor=11");
            return;
        }
        g_sys_cfg.i_floor_lsb[(idx == CAL_CH_I1) ? 0U : 1U] = (uint16_t)fl;
    }

    char gs[20];
    fmt_f32_fixed5(gs, sizeof(gs), g_sys_cfg.cal_gain[idx]);
    if (idx == CAL_CH_I1 || idx == CAL_CH_I2) {
        uint16_t fl = g_sys_cfg.i_floor_lsb[(idx == CAL_CH_I1) ? 0U : 1U];
        reply_ok("cfg.cal", "\"ch\":\"%s\",\"offset\":%d,\"gain\":%s,\"floor_lsb\":%u",
                 ch_s, g_sys_cfg.cal_offset_lsb[idx], gs, (unsigned)fl);
    } else {
        reply_ok("cfg.cal", "\"ch\":\"%s\",\"offset\":%d,\"gain\":%s",
                 ch_s, g_sys_cfg.cal_offset_lsb[idx], gs);
    }
}

static void handle_cfg_ina(const cmd_kv_t *kvs, uint32_t nkv)
{
    const char *ref1_s = kv_find(kvs, nkv, "ref1_mv");
    bool do_save = false;
    const char *save_s = kv_find(kvs, nkv, "save");
    if (save_s && !parse_bool01(save_s, &do_save)) {
        reply_err("cfg.ina", "INVALID_PARAM", "Invalid save parameter", "Use save=1 or save=0");
        return;
    }

    bool updated = false;
    if (ref1_s) {
        uint32_t mv = 0;
        if (!parse_u32(ref1_s, &mv) || mv > 3300U) {
            reply_err("cfg.ina", "INVALID_PARAM", "ref1_mv must be 0..3300 mV",
                      "Use ref1_mv=0 for GND (Rev1) or ref1_mv=1800 for 1.8V (Rev2)");
            return;
        }
        g_sys_cfg.ina_ref1_mv = (uint16_t)mv;
        /* Reset old mode's floor/offset so stale values from another PCB rev do not interfere */
        g_sys_cfg.i_floor_lsb[0] = 0U;
        g_sys_cfg.i_floor_lsb[1] = 0U;
        g_sys_cfg.cal_offset_lsb[CAL_CH_I1] = 0;
        g_sys_cfg.cal_offset_lsb[CAL_CH_I2] = 0;
        updated = true;
    }

    bool saved = false;
    if (do_save) {
        saved = bsp_flash_cfg_save();
        if (!saved) {
            reply_err("cfg.ina", "FLASH_WRITE_FAIL", "Failed to save INA241 REF1 config to Flash",
                      "Retry cfg.save");
            return;
        }
    }

    uint32_t vzero_mv = (uint32_t)g_sys_cfg.ina_ref1_mv / 2U;
    uint32_t zero_lsb = (uint32_t)(bsp_adc_get_ina_zero_lsb() + 0.5f);
    const char *mode = (g_sys_cfg.ina_ref1_mv > 0U) ? "biased_ref1" : "unidirectional_gnd";

    reply_ok("cfg.ina",
             "\"ref1_mv\":%u,\"ref2_mv\":0,\"vzero_mv\":%lu,\"zero_lsb_nom\":%lu,"
             "\"mode\":\"%s\",\"updated\":%s,\"saved\":%s",
             (unsigned)g_sys_cfg.ina_ref1_mv,
             (unsigned long)vzero_mv,
             (unsigned long)zero_lsb,
             mode,
             updated ? "true" : "false",
             saved ? "true" : "false");
}

static void handle_cfg_zero(const cmd_kv_t *kvs, uint32_t nkv)
{
    const char *ch_s = kv_find(kvs, nkv, "ch");
    bool do_ch1 = false, do_ch2 = false;
    if (!ch_s || streq(ch_s, "all")) {
        do_ch1 = true;
        do_ch2 = true;
    } else if (streq(ch_s, "1")) {
        do_ch1 = true;
    } else if (streq(ch_s, "2")) {
        do_ch2 = true;
    } else {
        reply_err("cfg.zero", "INVALID_PARAM", "Invalid ch parameter", "Use ch=1, ch=2, or ch=all");
        return;
    }

    uint32_t margin = 2U;
    const char *m_s = kv_find(kvs, nkv, "margin");
    if (m_s && (!parse_u32(m_s, &margin) || margin > 20U)) {
        reply_err("cfg.zero", "INVALID_PARAM", "margin must be 0..20 LSB", "Default margin=2");
        return;
    }

    bool do_save = true;
    const char *save_s = kv_find(kvs, nkv, "save");
    if (save_s && !parse_bool01(save_s, &do_save)) {
        reply_err("cfg.zero", "INVALID_PARAM", "Invalid save parameter", "Use save=1 or save=0");
        return;
    }

    if (bsp_adc_sync_get_mode() != ADC_SYNC_MODE_NORMAL) {
        reply_err("cfg.zero", "WAVE_BUSY", "Cannot run zero calibration while waveform capture is active",
                  "Wait for wave capture to finish or run wave.abort");
        return;
    }

    if ((do_ch1 && bsp_ext_en_get(1U)) || (do_ch2 && bsp_ext_en_get(2U))) {
        reply_err("cfg.zero", "CH_NOT_OFF", "Target power channel must be OFF during current zero calibration",
                  "Run pwr.set ch=<1|2> state=off before cfg.zero");
        return;
    }

    /* Sample 4 independent 32-ms windows (128 samples total @ 1 kHz) */
    uint32_t sum_i1 = 0, sum_i2 = 0;
    for (int k = 0; k < 4; k++) {
        bsp_delay_ms(35U);
        bsp_iwdg_feed();
        bsp_power_raw_t raw;
        bsp_adc_sync_get_avg_raw(&raw);
        sum_i1 += raw.i1;
        sum_i2 += raw.i2;
    }

    uint32_t idle1 = (sum_i1 + 2U) / 4U;
    uint32_t idle2 = (sum_i2 + 2U) / 4U;

    if (g_sys_cfg.ina_ref1_mv > 0U) {
        /* Biased REF1 mode (e.g., REF1=1.8V, REF2=GND): trim exact linear offset around V_REF1/2 */
        int32_t nom = (int32_t)(bsp_adc_get_ina_zero_lsb() + 0.5f);
        int32_t diff1 = (int32_t)idle1 - nom;
        int32_t diff2 = (int32_t)idle2 - nom;

        if ((do_ch1 && (diff1 < -150 || diff1 > 150)) ||
            (do_ch2 && (diff2 < -150 || diff2 > 150))) {
            reply_err("cfg.zero", "REF1_MISMATCH",
                      "Measured idle ADC code deviates >150 LSB from configured ina_ref1_mv/2 midpoint",
                      "Verify hardware REF1 voltage matches cfg.ina ref1_mv (use ref1_mv=0 if REF1 is GND)");
            return;
        }
        if (do_ch1) {
            g_sys_cfg.cal_offset_lsb[CAL_CH_I1] = (int16_t)diff1;
            g_sys_cfg.i_floor_lsb[0] = 0U;
        }
        if (do_ch2) {
            g_sys_cfg.cal_offset_lsb[CAL_CH_I2] = (int16_t)diff2;
            g_sys_cfg.i_floor_lsb[1] = 0U;
        }
    } else {
        /* REF1=GND mode: measure V_OL rail floor and set deadband clamp without shifting linear region */
        if ((do_ch1 && idle1 > 80U) || (do_ch2 && idle2 > 80U)) {
            reply_err("cfg.zero", "OFFSET_TOO_LARGE", "Measured idle current floor exceeds 80 LSB (~250 mA)",
                      "Verify no load current or external backpower is flowing through the shunt");
            return;
        }
        if (do_ch1) {
            g_sys_cfg.i_floor_lsb[0] = (uint16_t)(idle1 + margin);
            g_sys_cfg.cal_offset_lsb[CAL_CH_I1] = 0;
        }
        if (do_ch2) {
            g_sys_cfg.i_floor_lsb[1] = (uint16_t)(idle2 + margin);
            g_sys_cfg.cal_offset_lsb[CAL_CH_I2] = 0;
        }
    }

    bool saved = false;
    if (do_save) {
        saved = bsp_flash_cfg_save();
        if (!saved) {
            reply_err("cfg.zero", "FLASH_WRITE_FAIL", "Calibration updated in RAM but failed to save to Flash",
                      "Retry cfg.save");
            return;
        }
    }

    app_pwr_meas_t m1, m2;
    app_power_get_meas(1U, &m1);
    app_power_get_meas(2U, &m2);

    reply_ok("cfg.zero",
             "\"mode\":\"%s\",\"ina_ref1_mv\":%u,\"i1_idle_lsb\":%lu,\"i2_idle_lsb\":%lu,"
             "\"i1_offset_lsb\":%d,\"i2_offset_lsb\":%d,\"i1_floor_lsb\":%u,\"i2_floor_lsb\":%u,"
             "\"i1_ma\":%ld,\"i2_ma\":%ld,\"saved\":%s",
             (g_sys_cfg.ina_ref1_mv > 0U) ? "biased_ref1" : "unidirectional_gnd",
             (unsigned)g_sys_cfg.ina_ref1_mv,
             (unsigned long)idle1, (unsigned long)idle2,
             g_sys_cfg.cal_offset_lsb[CAL_CH_I1], g_sys_cfg.cal_offset_lsb[CAL_CH_I2],
             (unsigned)g_sys_cfg.i_floor_lsb[0], (unsigned)g_sys_cfg.i_floor_lsb[1],
             (long)m1.i_ma, (long)m2.i_ma,
             saved ? "true" : "false");
}

static void handle_cfg_save(void)
{
    if (bsp_flash_cfg_save()) {
        reply_ok("cfg.save", "\"saved\":true,\"addr\":\"0x%08lX\"", (unsigned long)BSP_FLASH_CFG_ADDR);
    } else {
        reply_err("cfg.save", "FLASH_WRITE_FAIL", "Failed to save configuration to Flash",
                  "Retry cfg.save");
    }
}

static void handle_cfg_reset(void)
{
    if (bsp_flash_cfg_reset()) {
        reply_ok("cfg.reset", "\"reset\":true");
    } else {
        reply_err("cfg.reset", "FLASH_WRITE_FAIL", "Failed to write default configuration to Flash",
                  "Retry cfg.reset");
    }
}

/* ==================== Line Parser & Dispatcher ==================== */

static void dispatch_line(char *line)
{
    /* Strip leading whitespace */
    while (*line && (*line == ' ' || *line == '\t')) {
        line++;
    }
    /* Strip trailing whitespace */
    size_t len = strlen(line);
    while (len > 0 && (line[len - 1] == ' ' || line[len - 1] == '\t')) {
        line[--len] = '\0';
    }
    if (len == 0U) {
        return; /* Ignore blank lines */
    }

    /* Tokenize by space/tab */
    char *tokens[CMD_MAX_KV + 1U];
    uint32_t ntok = 0;
    char *p = line;
    while (*p && ntok < (CMD_MAX_KV + 1U)) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        tokens[ntok++] = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        if (*p) *p++ = '\0';
    }
    if (ntok == 0U) {
        return;
    }

    char *cmd = tokens[0];
    str_tolower(cmd);

    cmd_kv_t kvs[CMD_MAX_KV];
    uint32_t nkv = 0;
    for (uint32_t i = 1U; i < ntok; i++) {
        char *eq = strchr(tokens[i], '=');
        if (!eq || eq == tokens[i] || *(eq + 1) == '\0') {
            reply_err(cmd, "SYNTAX_ERROR", "Parameters must use key=value format",
                      "Example: pwr.set ch=1 state=on (run sys.help for full syntax)");
            return;
        }
        *eq = '\0';
        char *k = tokens[i];
        char *v = eq + 1;
        str_tolower(k);
        str_tolower(v);
        kvs[nkv].key = k;
        kvs[nkv].val = v;
        nkv++;
    }

    /* Refresh Agent lease watchdog on any well-formed command */
    s_lease_last_ms = bsp_millis();
    if (s_lease_expired && !streq(cmd, "sys.status")) {
        s_lease_expired = false;
    }

    /* Route command */
    if      (streq(cmd, "sys.ping"))     handle_sys_ping();
    else if (streq(cmd, "sys.info"))     handle_sys_info();
    else if (streq(cmd, "sys.help"))     handle_sys_help(kvs, nkv);
    else if (streq(cmd, "sys.status"))   handle_sys_status();
    else if (streq(cmd, "sys.lease"))    handle_sys_lease(kvs, nkv);
    else if (streq(cmd, "oe.set"))       handle_oe_set(kvs, nkv);
    else if (streq(cmd, "level.sense"))  handle_level_sense();
    else if (streq(cmd, "level.auto"))   handle_level_auto(kvs, nkv);
    else if (streq(cmd, "level.set"))    handle_level_set(kvs, nkv);
    else if (streq(cmd, "level.guard"))  handle_level_guard(kvs, nkv);
    else if (streq(cmd, "pwr.set"))      handle_pwr_set(kvs, nkv);
    else if (streq(cmd, "pwr.cycle"))    handle_pwr_cycle(kvs, nkv);
    else if (streq(cmd, "pwr.prot"))     handle_pwr_prot(kvs, nkv);
    else if (streq(cmd, "pwr.clear"))    handle_pwr_clear(kvs, nkv);
    else if (streq(cmd, "meas.get"))     handle_meas_get(kvs, nkv);
    else if (streq(cmd, "meas.energy"))  handle_meas_energy(kvs, nkv);
    else if (streq(cmd, "wave.capture")) handle_wave_capture(kvs, nkv);
    else if (streq(cmd, "wave.status"))  handle_wave_status();
    else if (streq(cmd, "wave.stats"))   handle_wave_stats();
    else if (streq(cmd, "wave.read"))    handle_wave_read();
    else if (streq(cmd, "wave.abort"))   handle_wave_abort();
    else if (streq(cmd, "cfg.cal"))      handle_cfg_cal(kvs, nkv);
    else if (streq(cmd, "cfg.ina"))      handle_cfg_ina(kvs, nkv);
    else if (streq(cmd, "cfg.zero"))     handle_cfg_zero(kvs, nkv);
    else if (streq(cmd, "cfg.save"))     handle_cfg_save();
    else if (streq(cmd, "cfg.reset"))    handle_cfg_reset();
    else {
        reply_err(cmd, "UNKNOWN_CMD", "Unknown command", "Run sys.help to list all supported commands");
    }
}

void app_cmd_init(void)
{
    s_line_len = 0;
    s_prev_was_cr = false;
    s_lease_sec = 0;
    s_lease_last_ms = bsp_millis();
    s_lease_expired = false;
}

void app_cmd_poll(void)
{
    bsp_uart7_rx_poll_errors();

    /* Pause command dispatch while binary waveform upload is transmitting */
    if (app_wave_is_sending()) {
        return;
    }

    uint8_t rx_chunk[128];
    uint32_t n = bsp_uart7_rx_read(rx_chunk, sizeof(rx_chunk));
    for (uint32_t i = 0; i < n; i++) {
        uint8_t ch = rx_chunk[i];

        /* Cross-platform line endings: \r\n (Windows), \n (Linux), \r (legacy) */
        if (ch == '\r') {
            s_prev_was_cr = true;
            s_line_buf[s_line_len] = '\0';
            s_line_len = 0;
            dispatch_line(s_line_buf);
            if (app_wave_is_sending()) {
                return;
            }
            continue;
        }
        if (ch == '\n') {
            if (s_prev_was_cr) {
                /* Merge \r\n into a single line terminator */
                s_prev_was_cr = false;
                continue;
            }
            s_line_buf[s_line_len] = '\0';
            s_line_len = 0;
            dispatch_line(s_line_buf);
            if (app_wave_is_sending()) {
                return;
            }
            continue;
        }

        s_prev_was_cr = false;
        if (ch == '\0') {
            continue;
        }
        if (s_line_len < (CMD_LINE_MAX - 1U)) {
            s_line_buf[s_line_len++] = (char)ch;
        } else {
            /* Line overflow: reset and report error on next EOL */
            s_line_len = 0;
        }
    }
}

void app_lease_poll(void)
{
    if (s_lease_sec == 0U || s_lease_expired) {
        return;
    }
    uint32_t elapsed_ms = (uint32_t)(bsp_millis() - s_lease_last_ms);
    if (elapsed_ms >= s_lease_sec * 1000U) {
        s_lease_expired = true;
        app_power_force_all_off();
        (void)app_level_set_oe(false);
        bsp_log("[LEASE] Expired after %lu s -> EXT_EN1/2 & OE forced OFF\r\n",
                (unsigned long)s_lease_sec);
    }
}

uint32_t app_lease_get_sec(void)
{
    return s_lease_sec;
}

uint32_t app_lease_get_remaining_ms(void)
{
    if (s_lease_sec == 0U || s_lease_expired) {
        return 0U;
    }
    uint32_t limit = s_lease_sec * 1000U;
    uint32_t elapsed = (uint32_t)(bsp_millis() - s_lease_last_ms);
    return (elapsed < limit) ? (limit - elapsed) : 0U;
}

bool app_lease_was_expired(void)
{
    return s_lease_expired;
}
