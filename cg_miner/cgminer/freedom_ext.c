/*
 * Nano3S Freedom OS Extensions for Canaan Official cg_miner
 * Hardware-native implementation over mm_miner IPC & cgminer core.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>
#include <pthread.h>
#include <jansson.h>

#include "miner.h"
#include "driver-avalon.h"
#include "mm_miner.h"
#include "poolcfg.h"
#include "logging.h"
#include "freedom_ext.h"

extern void service_msg_data_send(uint16_t type, uint8_t *p_data, uint16_t data_len);

static pthread_mutex_t s_freedom_lock = PTHREAD_MUTEX_INITIALIZER;
static freedom_state_t s_state = {
    .dual_pool_enabled   = false,
    .dual_pool_mode      = "failover",
    .dual_pool_ratio_pct = 70,
    .profile_name        = "high",
    .autotune_enabled    = false,
    .autotune_throttled  = false,
    .autotune_reason     = "nominal",
    .led_enabled         = true,
    .led_mode            = "breathe",
    .led_color           = "F7931A",
    .led_brightness      = 75,
    .disp_enabled        = true,
    .disp_screen         = 0,
    .disp_brightness     = 85,
    .disp_auto_rotate    = false,
    .disp_rotate_sec     = 10,
};

static time_t s_last_autotune_ts = 0;
static time_t s_last_split_switch_ts = 0;
static time_t s_last_led_sync_ts = 0;
static time_t s_last_disp_rot_ts = 0;
static int    s_split_active_pool = 0; /* 0 or 1 */
static uint32_t s_split_slot_counter = 0;

static void save_freedom_cfg_locked(void)
{
    json_t *root = json_object();
    if (!root) return;

    json_object_set_new(root, "dual_pool_enabled", json_boolean(s_state.dual_pool_enabled));
    json_object_set_new(root, "dual_pool_mode", json_string(s_state.dual_pool_mode));
    json_object_set_new(root, "dual_pool_ratio_pct", json_integer(s_state.dual_pool_ratio_pct));
    json_object_set_new(root, "profile_name", json_string(s_state.profile_name));
    json_object_set_new(root, "autotune_enabled", json_boolean(s_state.autotune_enabled));

    json_object_set_new(root, "led_enabled", json_boolean(s_state.led_enabled));
    json_object_set_new(root, "led_mode", json_string(s_state.led_mode));
    json_object_set_new(root, "led_color", json_string(s_state.led_color));
    json_object_set_new(root, "led_brightness", json_integer(s_state.led_brightness));

    json_object_set_new(root, "disp_enabled", json_boolean(s_state.disp_enabled));
    json_object_set_new(root, "disp_screen", json_integer(s_state.disp_screen));
    json_object_set_new(root, "disp_brightness", json_integer(s_state.disp_brightness));
    json_object_set_new(root, "disp_auto_rotate", json_boolean(s_state.disp_auto_rotate));
    json_object_set_new(root, "disp_rotate_sec", json_integer(s_state.disp_rotate_sec));

    char *dump = json_dumps(root, JSON_INDENT(2));
    if (dump) {
        FILE *f = fopen(FREEDOM_CFG_PATH, "w");
        if (f) {
            fputs(dump, f);
            fclose(f);
        }
        free(dump);
    }
    json_decref(root);
}

static void apply_cgminer_pool_strategy_locked(void)
{
    if (s_state.dual_pool_enabled && strcmp(s_state.dual_pool_mode, "split") == 0) {
        pool_strategy = POOL_LOADBALANCE;
        if (total_pools >= 2 && pools && pools[0] && pools[1]) {
            pools[0]->quota = s_state.dual_pool_ratio_pct;
            pools[1]->quota = 100 - s_state.dual_pool_ratio_pct;
            if (total_pools >= 3 && pools[2]) {
                pools[2]->quota = 0;
            }
            adjust_quota_gcd();
        }
    } else {
        pool_strategy = POOL_FAILOVER;
        if (total_pools >= 2 && pools && pools[0] && pools[1]) {
            pools[0]->quota = 100;
            pools[1]->quota = 100;
            adjust_quota_gcd();
        }
    }
}

void freedom_ext_init(void)
{
    pthread_mutex_lock(&s_freedom_lock);
    json_error_t err;
    json_t *root = json_load_file(FREEDOM_CFG_PATH, 0, &err);
    if (root && json_is_object(root)) {
        json_t *v;
        if ((v = json_object_get(root, "dual_pool_enabled")))
            s_state.dual_pool_enabled = json_is_true(v);
        if ((v = json_object_get(root, "dual_pool_mode")) && json_is_string(v))
            snprintf(s_state.dual_pool_mode, sizeof(s_state.dual_pool_mode), "%s", json_string_value(v));
        if ((v = json_object_get(root, "dual_pool_ratio_pct")) && json_is_integer(v)) {
            int r = (int)json_integer_value(v);
            if (r >= 1 && r <= 99) s_state.dual_pool_ratio_pct = r;
        }
        if ((v = json_object_get(root, "profile_name")) && json_is_string(v))
            snprintf(s_state.profile_name, sizeof(s_state.profile_name), "%s", json_string_value(v));
        if ((v = json_object_get(root, "autotune_enabled")))
            s_state.autotune_enabled = json_is_true(v);

        if ((v = json_object_get(root, "led_enabled")))
            s_state.led_enabled = json_is_true(v);
        if ((v = json_object_get(root, "led_mode")) && json_is_string(v))
            snprintf(s_state.led_mode, sizeof(s_state.led_mode), "%s", json_string_value(v));
        if ((v = json_object_get(root, "led_color")) && json_is_string(v))
            snprintf(s_state.led_color, sizeof(s_state.led_color), "%s", json_string_value(v));
        if ((v = json_object_get(root, "led_brightness")) && json_is_integer(v))
            s_state.led_brightness = (int)json_integer_value(v);

        if ((v = json_object_get(root, "disp_enabled")))
            s_state.disp_enabled = json_is_true(v);
        if ((v = json_object_get(root, "disp_screen")) && json_is_integer(v))
            s_state.disp_screen = (int)json_integer_value(v);
        if ((v = json_object_get(root, "disp_brightness")) && json_is_integer(v))
            s_state.disp_brightness = (int)json_integer_value(v);
        if ((v = json_object_get(root, "disp_auto_rotate")))
            s_state.disp_auto_rotate = json_is_true(v);
        if ((v = json_object_get(root, "disp_rotate_sec")) && json_is_integer(v))
            s_state.disp_rotate_sec = (int)json_integer_value(v);
    } else {
        save_freedom_cfg_locked();
    }
    if (root) json_decref(root);

    apply_cgminer_pool_strategy_locked();
    pthread_mutex_unlock(&s_freedom_lock);
    applog(LOG_NOTICE, "Freedom OS extensions initialized (DualPool=%s/%s %d%%, Profile=%s)",
           s_state.dual_pool_enabled ? "on" : "off", s_state.dual_pool_mode,
           s_state.dual_pool_ratio_pct, s_state.profile_name);
}

static bool pool_is_live(struct pool *p)
{
    if (!p || p->removed) return false;
    if (p->enabled != POOL_ENABLED) return false;
    if (p->idle || !p->stratum_active || !p->swork.job_id) return false;
    return true;
}

bool freedom_should_rotate_split_work(void)
{
    bool rotate = false;
    pthread_mutex_lock(&s_freedom_lock);
    if (s_state.dual_pool_enabled && strcmp(s_state.dual_pool_mode, "split") == 0 &&
        total_pools >= 2 && pool_is_live(pools[0]) && pool_is_live(pools[1])) {
        time_t now = time(NULL);
        /* Rotate pool slice every 12 seconds using ratio-weighted slot */
        if (now - s_last_split_switch_ts >= 12) {
            s_last_split_switch_ts = now;
            rotate = true;
        }
    }
    pthread_mutex_unlock(&s_freedom_lock);
    return rotate;
}

struct pool *freedom_select_pool_for_work(void)
{
    struct pool *selected = current_pool();

    pthread_mutex_lock(&s_freedom_lock);
    if (s_state.dual_pool_enabled && strcmp(s_state.dual_pool_mode, "split") == 0 && total_pools >= 2) {
        bool p0_ok = pool_is_live(pools[0]);
        bool p1_ok = pool_is_live(pools[1]);

        if (p0_ok && p1_ok) {
            /* Deterministic proportional split across a 10-slot cadence (or 20-slot for 5% granularity) */
            uint32_t slot = s_split_slot_counter % 20;
            s_split_slot_counter++;
            int p0_slots = (s_state.dual_pool_ratio_pct * 20 + 50) / 100;
            if (p0_slots < 1) p0_slots = 1;
            if (p0_slots > 19) p0_slots = 19;

            s_split_active_pool = ((int)slot < p0_slots) ? 0 : 1;
            selected = pools[s_split_active_pool];
        } else if (p0_ok) {
            s_split_active_pool = 0;
            selected = pools[0];
        } else if (p1_ok) {
            s_split_active_pool = 1;
            selected = pools[1];
        }
    } else {
        s_split_active_pool = selected ? selected->pool_no : 0;
    }
    pthread_mutex_unlock(&s_freedom_lock);

    return selected;
}

static void send_led_ipc(bool enabled, uint8_t effect, uint8_t bright, uint32_t temper, uint32_t rgb)
{
    uint8_t ledmode = enabled ? LED_MODE_DAY : LED_MODE_DARK;
    uint16_t type_mode = (AVA_P_SET_PERIPH << 8) | AVA_P_SET_PERIPH_LEDMODE;
    service_msg_data_send(type_mode, &ledmode, sizeof(ledmode));

    if (enabled) {
        ledinfo led;
        memset(&led, 0, sizeof(led));
        led.effect = effect;
        led.bright = bright;
        led.temper = temper;
        led.rgb    = rgb;
        uint16_t type_day = (AVA_P_SET_PERIPH << 8) | AVA_P_SET_PERIPH_LEDDAY;
        service_msg_data_send(type_day, (uint8_t *)&led, sizeof(led));
    }
}

static uint32_t parse_hex_rgb(const char *hex)
{
    if (!hex) return 0xF7931A;
    if (hex[0] == '#') hex++;
    unsigned int r = 247, g = 147, b = 26;
    if (sscanf(hex, "%02x%02x%02x", &r, &g, &b) == 3) {
        return ((r & 0xFF) << 16) | ((g & 0xFF) << 8) | (b & 0xFF);
    }
    return 0xF7931A;
}

int freedom_set_led(bool enabled, const char *mode, const char *hex_rgb, int brightness)
{
    pthread_mutex_lock(&s_freedom_lock);
    s_state.led_enabled = enabled;
    if (mode && *mode)
        snprintf(s_state.led_mode, sizeof(s_state.led_mode), "%s", mode);
    if (hex_rgb && strlen(hex_rgb) >= 6) {
        const char *h = (hex_rgb[0] == '#') ? hex_rgb + 1 : hex_rgb;
        snprintf(s_state.led_color, sizeof(s_state.led_color), "%.6s", h);
    }
    if (brightness < 0) brightness = 0;
    if (brightness > 100) brightness = 100;
    s_state.led_brightness = brightness;

    uint32_t rgb = parse_hex_rgb(s_state.led_color);
    uint8_t effect = LED_BREATH;
    bool eff_enabled = s_state.led_enabled;

    if (!eff_enabled || strcmp(s_state.led_mode, "off") == 0) {
        eff_enabled = false;
        effect = LED_DARK;
    } else if (strcmp(s_state.led_mode, "static") == 0) {
        effect = LED_LIGHTCONTINUE;
    } else if (strcmp(s_state.led_mode, "blink") == 0) {
        effect = LED_BLINK;
    } else if (strcmp(s_state.led_mode, "breathe") == 0) {
        effect = LED_BREATH;
    } else if (strcmp(s_state.led_mode, "rainbow") == 0) {
        effect = LED_COLORCYCLE;
    } else if (strcmp(s_state.led_mode, "status_sync") == 0) {
        effect = LED_LIGHTCONTINUE;
        rgb = 0x10B981; /* Initial emerald until next telemetry tick */
    }

    send_led_ipc(eff_enabled, effect, (uint8_t)s_state.led_brightness, 50, rgb);
    save_freedom_cfg_locked();
    pthread_mutex_unlock(&s_freedom_lock);

    applog(LOG_OP, "Freedom LED set: enabled=%d mode=%s color=#%s bright=%d%%",
           eff_enabled, s_state.led_mode, s_state.led_color, s_state.led_brightness);
    return 0;
}

int freedom_set_display(bool enabled, int screen_id, int brightness, bool auto_rotate, int rotate_sec)
{
    uint16_t type = (AVA_P_SET_PERIPH << 8) | AVA_P_SET_PERIPH_LCD;
    uint16_t data[2] = {0, 0};

    pthread_mutex_lock(&s_freedom_lock);
    s_state.disp_enabled = enabled;
    if (screen_id >= 0 && screen_id <= 3)
        s_state.disp_screen = screen_id;
    if (brightness < 0) brightness = 0;
    if (brightness > 100) brightness = 100;
    s_state.disp_brightness = brightness;
    s_state.disp_auto_rotate = auto_rotate;
    if (rotate_sec >= 5 && rotate_sec <= 300)
        s_state.disp_rotate_sec = rotate_sec;

    /* Key 0: On/Off */
    data[0] = 0;
    data[1] = enabled ? 1 : 0;
    service_msg_data_send(type, (uint8_t *)data, sizeof(data));

    if (enabled) {
        /* Key 1: Screen ID */
        data[0] = 1;
        data[1] = (uint16_t)s_state.disp_screen;
        service_msg_data_send(type, (uint8_t *)data, sizeof(data));

        /* Key 2: Backlight Brightness */
        data[0] = 2;
        data[1] = (uint16_t)s_state.disp_brightness;
        service_msg_data_send(type, (uint8_t *)data, sizeof(data));
    }

    save_freedom_cfg_locked();
    pthread_mutex_unlock(&s_freedom_lock);

    applog(LOG_OP, "Freedom LCD set: on=%d screen=%d bright=%d%% autorotate=%d",
           s_state.disp_enabled, s_state.disp_screen, s_state.disp_brightness, s_state.disp_auto_rotate);
    return 0;
}

int freedom_set_profile(const char *profile_name)
{
    if (!profile_name || !*profile_name) return -1;

    struct cgpu_info *cgpu = get_devices(0);
    struct avalon_info *info = cgpu ? (struct avalon_info *)cgpu->device_data : NULL;
    uint8_t mode = WORK_MODE_HIGH;
    bool autotune = false;

    if (strcasecmp(profile_name, "low") == 0) {
        mode = WORK_MODE_LOW;
    } else if (strcasecmp(profile_name, "medium") == 0 || strcasecmp(profile_name, "mid") == 0) {
        mode = WORK_MODE_MID;
    } else if (strcasecmp(profile_name, "high") == 0) {
        mode = WORK_MODE_HIGH;
    } else if (strcasecmp(profile_name, "autotune") == 0) {
        mode = WORK_MODE_HIGH;
        autotune = true;
    } else {
        return -1;
    }

    pthread_mutex_lock(&s_freedom_lock);
    snprintf(s_state.profile_name, sizeof(s_state.profile_name), "%s", autotune ? "autotune" : profile_name);
    s_state.autotune_enabled = autotune;
    s_state.autotune_throttled = false;
    snprintf(s_state.autotune_reason, sizeof(s_state.autotune_reason), autotune ? "monitoring" : "manual");
    save_freedom_cfg_locked();
    pthread_mutex_unlock(&s_freedom_lock);

    if (info && info->cali_info[0].aging_finished) {
        if (mode <= info->maxmode[0] && mode != info->workmode[0]) {
            uint16_t type = (AVA_P_SET_SYS << 8) | AVA_P_SET_SYS_MODE;
            service_msg_data_send(type, &mode, sizeof(uint8_t));
            applog(LOG_OP, "Freedom Profile -> mode %d (%s)", mode, s_state.profile_name);
        }
    }
    return 0;
}

int freedom_set_dualpool(bool enabled, const char *mode, int ratio_pct)
{
    pthread_mutex_lock(&s_freedom_lock);
    s_state.dual_pool_enabled = enabled;
    if (mode && *mode)
        snprintf(s_state.dual_pool_mode, sizeof(s_state.dual_pool_mode), "%s",
                 (strcasecmp(mode, "split") == 0) ? "split" : "failover");
    if (ratio_pct >= 1 && ratio_pct <= 99)
        s_state.dual_pool_ratio_pct = ratio_pct;

    apply_cgminer_pool_strategy_locked();
    save_freedom_cfg_locked();
    pthread_mutex_unlock(&s_freedom_lock);

    /* Ensure immediate work refresh on pool strategy switch */
    opt_work_update = true;
    applog(LOG_OP, "Freedom DualPool set: enabled=%d mode=%s ratio=%d%%",
           s_state.dual_pool_enabled, s_state.dual_pool_mode, s_state.dual_pool_ratio_pct);
    return 0;
}

void freedom_ext_tick(struct cgpu_info *avalon)
{
    if (!avalon || !avalon->device_data) return;
    struct avalon_info *info = (struct avalon_info *)avalon->device_data;
    time_t now = time(NULL);

    pthread_mutex_lock(&s_freedom_lock);

    /* 1. Auto-Rotate ST7789 LCD Screens if enabled */
    if (s_state.disp_enabled && s_state.disp_auto_rotate) {
        if (now - s_last_disp_rot_ts >= s_state.disp_rotate_sec) {
            s_last_disp_rot_ts = now;
            s_state.disp_screen = (s_state.disp_screen + 1) % 4;
            uint16_t type = (AVA_P_SET_PERIPH << 8) | AVA_P_SET_PERIPH_LCD;
            uint16_t data[2] = { 1, (uint16_t)s_state.disp_screen };
            service_msg_data_send(type, (uint8_t *)data, sizeof(data));
        }
    }

    /* 2. Status-Sync WS2812 LED telemetry mirror (every 3 seconds) */
    if (s_state.led_enabled && strcmp(s_state.led_mode, "status_sync") == 0) {
        if (now - s_last_led_sync_ts >= 3) {
            s_last_led_sync_ts = now;
            int max_temp = (int)info->miner[0].m_temp_summax;
            bool pool_ok = (total_pools > 0 && pools && pools[0] && pools[0]->stratum_active);
            uint32_t rgb = 0x10B981; /* Healthy Emerald */
            uint8_t eff = LED_LIGHTCONTINUE;

            if (!pool_ok) {
                rgb = 0xEF4444; /* Red blink: disconnected */
                eff = LED_BLINK;
            } else if (max_temp >= 80) {
                rgb = 0xEF4444; /* Solid Red: hot */
                eff = LED_LIGHTCONTINUE;
            } else if (max_temp >= 68) {
                rgb = 0xF59E0B; /* Amber: warm */
                eff = LED_BREATH;
            }
            send_led_ipc(true, eff, (uint8_t)s_state.led_brightness, 50, rgb);
        }
    }

    /* 3. Autonomous Thermal Safety + Silicon Auto-Tuner (every 20 seconds) */
    if (info->cali_info[0].aging_finished && (now - s_last_autotune_ts >= 20)) {
        s_last_autotune_ts = now;
        int wall_w = info->power_info[0][6];
        int max_t = (int)info->miner[0].m_temp_summax;
        uint8_t cur_mode = info->workmode[0];
        int8_t cur_lvl = (int8_t)(info->worklvl[0] & 0xff);
        int8_t min_lvl = (int8_t)((info->worklvl[0] & 0x00ff0000) >> 16);
        int8_t max_lvl = (int8_t)((info->worklvl[0] & 0xff000000) >> 24);

        /* Always enforce hard thermal & GaN PSU safety ceiling */
        if (max_t >= 89 || wall_w >= 141) {
            s_state.autotune_throttled = true;
            snprintf(s_state.autotune_reason, sizeof(s_state.autotune_reason),
                     "thermal/power guard (%dC, %dW)", max_t, wall_w);
            if (cur_lvl > min_lvl) {
                int8_t next_lvl = cur_lvl - 1;
                uint16_t type = (AVA_P_SET_SYS << 8) | AVA_P_SET_SYS_LEVEL;
                service_msg_data_send(type, (uint8_t *)&next_lvl, sizeof(uint8_t));
            } else if (cur_mode > WORK_MODE_LOW) {
                uint8_t next_mode = cur_mode - 1;
                uint16_t type = (AVA_P_SET_SYS << 8) | AVA_P_SET_SYS_MODE;
                service_msg_data_send(type, &next_mode, sizeof(uint8_t));
            }
        } else if (s_state.autotune_enabled) {
            /* Calculate hardware error ratio */
            double total_shares = (double)(total_accepted + total_rejected);
            double hw_err_pct = (total_shares > 10.0) ? ((double)hw_errors * 100.0 / total_shares) : 0.0;

            if (hw_err_pct > 2.5 || max_t >= 82) {
                s_state.autotune_throttled = true;
                snprintf(s_state.autotune_reason, sizeof(s_state.autotune_reason),
                         "step-down (temp=%dC err=%.1f%%)", max_t, hw_err_pct);
                if (cur_lvl > min_lvl) {
                    int8_t next_lvl = cur_lvl - 1;
                    uint16_t type = (AVA_P_SET_SYS << 8) | AVA_P_SET_SYS_LEVEL;
                    service_msg_data_send(type, (uint8_t *)&next_lvl, sizeof(uint8_t));
                }
            } else if (max_t <= 74 && wall_w > 0 && wall_w <= 135 && hw_err_pct < 0.8) {
                s_state.autotune_throttled = false;
                snprintf(s_state.autotune_reason, sizeof(s_state.autotune_reason),
                         "optimal silicon (%dC, %dW)", max_t, wall_w);
                if (cur_lvl < max_lvl) {
                    int8_t next_lvl = cur_lvl + 1;
                    uint16_t type = (AVA_P_SET_SYS << 8) | AVA_P_SET_SYS_LEVEL;
                    service_msg_data_send(type, (uint8_t *)&next_lvl, sizeof(uint8_t));
                }
            } else {
                s_state.autotune_throttled = false;
                snprintf(s_state.autotune_reason, sizeof(s_state.autotune_reason),
                         "steady state (%dC, %dW)", max_t, wall_w);
            }
        }
    }

    pthread_mutex_unlock(&s_freedom_lock);
}

void freedom_get_state(freedom_state_t *out)
{
    if (!out) return;
    pthread_mutex_lock(&s_freedom_lock);
    *out = s_state;
    pthread_mutex_unlock(&s_freedom_lock);
}

size_t freedom_build_status_json(char *buf, size_t max_len)
{
    struct cgpu_info *cgpu = get_devices(0);
    struct avalon_info *info = cgpu ? (struct avalon_info *)cgpu->device_data : NULL;

    freedom_state_t st;
    freedom_get_state(&st);

    double ghs_spd = info ? ((double)info->miner[0].mhsspd / 1000.0) : 0.0;
    double ths_spd = ghs_spd / 1000.0;
    int wall_w = info ? info->power_info[0][6] : 0;
    int vout = info ? info->power_info[0][2] : 0;
    int iout = info ? info->power_info[0][3] : 0;
    int inlet_t = info ? info->inlet_temp[0] : 0;
    int outlet_t = info ? info->outlet_temp[0] : 0;
    int max_t = info ? (int)info->miner[0].m_temp_summax : 0;
    int avg_t = info ? (int)info->miner[0].m_temp_sumavg : 0;
    int fan_rpm = info ? info->fan_cpm[0][0] : 0;
    int fan_pct = info ? info->fan_pct[0] : 0;
    float freq = info ? info->miner[0].freq : 0.0f;
    uint32_t asic_cnt = info ? info->asic_count[0] : 12;
    if (asic_cnt > 12) asic_cnt = 12;

    double eff = (ths_spd > 0.05 && wall_w > 0) ? ((double)wall_w / ths_spd) : 0.0;
    const char *prof = st.autotune_enabled ? "autotune" :
                       (info && info->workmode[0] == WORK_MODE_LOW ? "low" :
                        (info && info->workmode[0] == WORK_MODE_MID ? "medium" : "high"));

    char asics_json[1024] = "[";
    for (uint32_t k = 0; k < asic_cnt; k++) {
        int chip_t = (info && info->asics[0].asics_temp && info->asics[0].asics_temp[0])
                     ? (int)info->asics[0].asics_temp[0][k] : avg_t;
        int chip_v = (info && info->asics[0].asics_volt && info->asics[0].asics_volt[0])
                     ? (int)info->asics[0].asics_volt[0][k] : 0;
        int chip_f = (info && info->asics[0].asics_freq && info->asics[0].asics_freq[0])
                     ? (int)info->asics[0].asics_freq[0][k].pll[3] : (int)freq;
        char item[96];
        snprintf(item, sizeof(item), "%s{\"id\":%u,\"temp\":%d,\"mv\":%d,\"mhz\":%d}",
                 k > 0 ? "," : "", k + 1, chip_t, chip_v, chip_f);
        strncat(asics_json, item, sizeof(asics_json) - strlen(asics_json) - 2);
    }
    strcat(asics_json, "]");

    struct pool *p0 = (total_pools > 0 && pools) ? pools[0] : NULL;
    struct pool *p1 = (total_pools > 1 && pools) ? pools[1] : NULL;

    return (size_t)snprintf(buf, max_len,
        "{\n"
        "  \"device\": \"Canaan Avalon Nano 3S\",\n"
        "  \"firmware\": \"Freedom-OS-v0.3-OfficialSDK\",\n"
        "  \"profile\": \"%s\",\n"
        "  \"autotune\": {\"enabled\":%s,\"throttled\":%s,\"reason\":\"%s\"},\n"
        "  \"frequency_mhz\": %.0f,\n"
        "  \"voltage_mv\": %d,\n"
        "  \"current_ma\": %d,\n"
        "  \"power_w\": %d,\n"
        "  \"temperature_c\": %d,\n"
        "  \"inlet_temp_c\": %d,\n"
        "  \"outlet_temp_c\": %d,\n"
        "  \"fan_rpm\": %d,\n"
        "  \"fan_pct\": %d,\n"
        "  \"hashrate_ths\": %.2f,\n"
        "  \"efficiency_j_th\": %.1f,\n"
        "  \"shares_accepted\": %" PRId64 ",\n"
        "  \"shares_rejected\": %" PRId64 ",\n"
        "  \"hw_errors\": %d,\n"
        "  \"uptime_sec\": %.0f,\n"
        "  \"ping_ms\": %d,\n"
        "  \"asics\": %s,\n"
        "  \"dual_pool\": {\n"
        "    \"enabled\": %s,\n"
        "    \"mode\": \"%s\",\n"
        "    \"ratio_pct\": %d,\n"
        "    \"active_pool\": %d,\n"
        "    \"primary\": {\"url\":\"%s\",\"worker\":\"%s\",\"shares_accepted\":%" PRId64 ",\"shares_rejected\":%" PRId64 ",\"status\":\"%s\"},\n"
        "    \"secondary\": {\"url\":\"%s\",\"worker\":\"%s\",\"shares_accepted\":%" PRId64 ",\"shares_rejected\":%" PRId64 ",\"status\":\"%s\"}\n"
        "  },\n"
        "  \"led\": {\"enabled\":%s,\"mode\":\"%s\",\"color\":\"%s\",\"brightness_pct\":%d},\n"
        "  \"display\": {\"enabled\":%s,\"screen\":%d,\"brightness_pct\":%d,\"auto_rotate\":%s}\n"
        "}\n",
        prof,
        st.autotune_enabled ? "true" : "false",
        st.autotune_throttled ? "true" : "false",
        st.autotune_reason,
        freq, vout, iout, wall_w, max_t, inlet_t, outlet_t, fan_rpm, fan_pct,
        ths_spd, eff, total_accepted, total_rejected, hw_errors, total_secs,
        cgpu ? cgpu->share_ping : 0,
        asics_json,
        st.dual_pool_enabled ? "true" : "false",
        st.dual_pool_mode,
        st.dual_pool_ratio_pct,
        s_split_active_pool,
        (p0 && p0->rpc_url) ? p0->rpc_url : "",
        (p0 && p0->rpc_user) ? p0->rpc_user : "",
        p0 ? p0->accepted : 0,
        p0 ? p0->rejected : 0,
        (p0 && p0->stratum_active) ? "mining" : "offline",
        (p1 && p1->rpc_url) ? p1->rpc_url : "",
        (p1 && p1->rpc_user) ? p1->rpc_user : "",
        p1 ? p1->accepted : 0,
        p1 ? p1->rejected : 0,
        (p1 && p1->stratum_active) ? "mining" : (strcmp(st.dual_pool_mode, "failover") == 0 ? "standby" : "offline"),
        st.led_enabled ? "true" : "false",
        st.led_mode,
        st.led_color,
        st.led_brightness,
        st.disp_enabled ? "true" : "false",
        st.disp_screen,
        st.disp_brightness,
        st.disp_auto_rotate ? "true" : "false"
    );
}

size_t freedom_build_metrics_prom(char *buf, size_t max_len)
{
    struct cgpu_info *cgpu = get_devices(0);
    struct avalon_info *info = cgpu ? (struct avalon_info *)cgpu->device_data : NULL;
    freedom_state_t st;
    freedom_get_state(&st);

    double ths = info ? ((double)info->miner[0].mhsspd / 1000000.0) : 0.0;
    int wall_w = info ? info->power_info[0][6] : 0;
    int max_t = info ? (int)info->miner[0].m_temp_summax : 0;
    int fan_rpm = info ? info->fan_cpm[0][0] : 0;
    int64_t p0_acc = (total_pools > 0 && pools && pools[0]) ? pools[0]->accepted : 0;
    int64_t p1_acc = (total_pools > 1 && pools && pools[1]) ? pools[1]->accepted : 0;

    return (size_t)snprintf(buf, max_len,
        "# HELP miner_hashrate_ths Current Nano 3S hashrate in TH/s\n"
        "# TYPE miner_hashrate_ths gauge\n"
        "miner_hashrate_ths %.2f\n"
        "# HELP miner_power_watts Wall power draw in Watts\n"
        "# TYPE miner_power_watts gauge\n"
        "miner_power_watts %d\n"
        "# HELP miner_temperature_c Max ASIC die temperature in Celsius\n"
        "# TYPE miner_temperature_c gauge\n"
        "miner_temperature_c %d\n"
        "# HELP miner_fan_rpm Fan rotation speed\n"
        "# TYPE miner_fan_rpm gauge\n"
        "miner_fan_rpm %d\n"
        "# HELP miner_shares_accepted Accepted shares total\n"
        "# TYPE miner_shares_accepted counter\n"
        "miner_shares_accepted %" PRId64 "\n"
        "# HELP miner_pool_shares_accepted Shares accepted per pool\n"
        "# TYPE miner_pool_shares_accepted counter\n"
        "miner_pool_shares_accepted{pool=\"primary\"} %" PRId64 "\n"
        "miner_pool_shares_accepted{pool=\"secondary\"} %" PRId64 "\n"
        "# HELP miner_dualpool_ratio_pct Primary pool split ratio percentage\n"
        "# TYPE miner_dualpool_ratio_pct gauge\n"
        "miner_dualpool_ratio_pct %d\n",
        ths, wall_w, max_t, fan_rpm, total_accepted, p0_acc, p1_acc, st.dual_pool_ratio_pct
    );
}
