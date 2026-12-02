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
    .split_active_pool   = 0,
};

static time_t s_last_autotune_ts = 0;
static time_t s_last_split_switch_ts = 0;
static time_t s_last_led_sync_ts = 0;
static time_t s_last_disp_rot_ts = 0;
static int    s_split_active_pool = 0; /* 0 or 1 */
static uint32_t s_split_slot_counter = 0;
static bool   s_hw_synced = false;

static void json_escape_str(const char *src, char *dst, size_t dst_sz)
{
    size_t j = 0;
    if (!dst || dst_sz == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    for (size_t i = 0; src[i] != '\0' && j + 2 < dst_sz; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '"' || c == '\\') {
            if (j + 3 >= dst_sz) break;
            dst[j++] = '\\';
            dst[j++] = (char)c;
        } else if (c >= 0x20) {
            dst[j++] = (char)c;
        }
    }
    dst[j] = '\0';
}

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
        if ((v = json_object_get(root, "led_brightness")) && json_is_integer(v)) {
            int lb = (int)json_integer_value(v);
            if (lb >= 0 && lb <= 100) s_state.led_brightness = lb;
        }

        if ((v = json_object_get(root, "disp_enabled")))
            s_state.disp_enabled = json_is_true(v);
        if ((v = json_object_get(root, "disp_screen")) && json_is_integer(v)) {
            int sc = (int)json_integer_value(v);
            if (sc >= 0 && sc <= 3) s_state.disp_screen = sc;
        }
        if ((v = json_object_get(root, "disp_brightness")) && json_is_integer(v)) {
            int db = (int)json_integer_value(v);
            if (db >= 0 && db <= 100) s_state.disp_brightness = db;
        }
        if ((v = json_object_get(root, "disp_auto_rotate")))
            s_state.disp_auto_rotate = json_is_true(v);
        if ((v = json_object_get(root, "disp_rotate_sec")) && json_is_integer(v)) {
            int rs = (int)json_integer_value(v);
            if (rs >= 5 && rs <= 300) s_state.disp_rotate_sec = rs;
        }
    } else {
        save_freedom_cfg_locked();
    }
    if (root) json_decref(root);

    apply_cgminer_pool_strategy_locked();
    bool dp_en = s_state.dual_pool_enabled;
    char dp_mode[16];
    snprintf(dp_mode, sizeof(dp_mode), "%s", s_state.dual_pool_mode);
    int dp_ratio = s_state.dual_pool_ratio_pct;
    char prof[16];
    snprintf(prof, sizeof(prof), "%s", s_state.profile_name);
    pthread_mutex_unlock(&s_freedom_lock);

    applog(LOG_NOTICE, "Freedom OS extensions initialized (DualPool=%s/%s %d%%, Profile=%s)",
           dp_en ? "on" : "off", dp_mode, dp_ratio, prof);
}

static bool pool_is_live(struct pool *p)
{
    if (!p || p->removed) return false;
    if (p->enabled != POOL_ENABLED) return false;
    if (!p->has_stratum || p->idle || !p->stratum_active || !p->swork.job_id || p->coinbase_len <= 0)
        return false;
    return true;
}

static int calc_split_target_locked(uint32_t slot)
{
    int p0_slots = (s_state.dual_pool_ratio_pct * 20 + 50) / 100;
    if (p0_slots < 1) p0_slots = 1;
    if (p0_slots > 19) p0_slots = 19;
    return ((int)(slot % 20) < p0_slots) ? 0 : 1;
}

bool freedom_should_rotate_split_work(int current_pool_no)
{
    bool rotate = false;
    pthread_mutex_lock(&s_freedom_lock);
    if (s_state.dual_pool_enabled && strcmp(s_state.dual_pool_mode, "split") == 0 &&
        total_pools >= 2 && pools && pool_is_live(pools[0]) && pool_is_live(pools[1])) {
        time_t now = time(NULL);
        /* Check slice every 12s; force refresh at least every 36s or whenever active pool switches */
        if (now - s_last_split_switch_ts >= 12) {
            int next_pool = calc_split_target_locked(s_split_slot_counter);
            if (next_pool != current_pool_no || (now - s_last_split_switch_ts >= 36)) {
                s_last_split_switch_ts = now;
                rotate = true;
            } else {
                /* Advance slot in place so 70/30 cadence stays exact without redundant IPC push */
                s_last_split_switch_ts = now;
                s_split_slot_counter++;
            }
        }
    }
    pthread_mutex_unlock(&s_freedom_lock);
    return rotate;
}

struct pool *freedom_select_pool_for_work(void)
{
    struct pool *selected = current_pool();

    pthread_mutex_lock(&s_freedom_lock);
    if (s_state.dual_pool_enabled && strcmp(s_state.dual_pool_mode, "split") == 0 && total_pools >= 2 && pools) {
        bool p0_ok = pool_is_live(pools[0]);
        bool p1_ok = pool_is_live(pools[1]);

        if (p0_ok && p1_ok) {
            s_split_active_pool = calc_split_target_locked(s_split_slot_counter);
            s_split_slot_counter++;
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
    s_state.split_active_pool = s_split_active_pool;
    pthread_mutex_unlock(&s_freedom_lock);

    return selected;
}

/*
 * mm_miner note (verified via disassembly of mmu_ledmode_dark & mmu_set_periph_ledday):
 * Sending LED_MODE_DARK disables BOTH WS2812 LEDs and ST7789 LCD in mm_miner!
 * To turn OFF only the LED while leaving the LCD active, stay in LED_MODE_DAY
 * and send AVA_P_SET_PERIPH_LEDDAY with effect = LED_DARK (0).
 */
static void send_led_ipc(bool enabled, bool disp_enabled, uint8_t effect, uint8_t bright, uint32_t temper, uint32_t rgb)
{
    struct cgpu_info *cgpu = get_devices(0);
    struct avalon_info *info = cgpu ? (struct avalon_info *)cgpu->device_data : NULL;

    uint8_t ledmode = (!enabled && !disp_enabled) ? LED_MODE_DARK : LED_MODE_DAY;
    uint16_t type_mode = (AVA_P_SET_PERIPH << 8) | AVA_P_SET_PERIPH_LEDMODE;
    service_msg_data_send(type_mode, &ledmode, sizeof(ledmode));
    if (info)
        info->ledmode = ledmode;

    if (ledmode == LED_MODE_DAY) {
        ledinfo led;
        memset(&led, 0, sizeof(led));
        led.effect = enabled ? effect : LED_DARK;
        led.bright = enabled ? bright : 0;
        led.temper = temper;
        led.rgb    = enabled ? rgb : 0;
        uint16_t type_day = (AVA_P_SET_PERIPH << 8) | AVA_P_SET_PERIPH_LEDDAY;
        service_msg_data_send(type_day, (uint8_t *)&led, sizeof(led));
    }
}

/*
 * mm_miner note (verified via disassembly of mmu_set_periph):
 * key 0 = lcd_show_onoff(val) -> 0=off, 1=on (NOTE: sets backlight=100 when turning on!)
 * key 1 = lcd_bl_set_duty_cycle(val) -> brightness 0..100 (MUST be sent AFTER key 0!)
 * key 2 = lcd_show_update(0, val) -> valid screen IDs in mm_miner are strictly 1..3!
 */
static uint16_t ui_screen_to_mm(int screen_id)
{
    int mapped = 1 + (screen_id % 3);
    if (mapped < 1) mapped = 1;
    if (mapped > 3) mapped = 3;
    return (uint16_t)mapped;
}

static void send_display_ipc(bool enabled, int screen_id, int brightness)
{
    uint16_t type = (AVA_P_SET_PERIPH << 8) | AVA_P_SET_PERIPH_LCD;
    uint16_t data[2] = {0, 0};

    /* Key 0: On/Off */
    data[0] = 0;
    data[1] = enabled ? 1 : 0;
    service_msg_data_send(type, (uint8_t *)data, sizeof(data));

    if (enabled) {
        /* Key 2: Screen ID (1..3 in mm_miner) */
        data[0] = 2;
        data[1] = ui_screen_to_mm(screen_id);
        service_msg_data_send(type, (uint8_t *)data, sizeof(data));

        /* Key 1: Backlight Duty Cycle (sent AFTER Key 0 so Key 0's 100% reset is overridden) */
        data[0] = 1;
        data[1] = (uint16_t)brightness;
        service_msg_data_send(type, (uint8_t *)data, sizeof(data));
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

static uint8_t led_mode_to_effect(const char *mode_str, bool enabled, uint32_t *rgb_inout)
{
    if (!enabled || strcmp(mode_str, "off") == 0)
        return LED_DARK;
    if (strcmp(mode_str, "static") == 0)
        return LED_LIGHTCONTINUE;
    if (strcmp(mode_str, "blink") == 0)
        return LED_BLINK;
    if (strcmp(mode_str, "rainbow") == 0)
        return LED_COLORCYCLE;
    if (strcmp(mode_str, "status_sync") == 0) {
        *rgb_inout = 0x10B981;
        return LED_LIGHTCONTINUE;
    }
    return LED_BREATH;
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
    bool eff_enabled = s_state.led_enabled && (strcmp(s_state.led_mode, "off") != 0);
    uint8_t effect = led_mode_to_effect(s_state.led_mode, eff_enabled, &rgb);
    bool disp_en = s_state.disp_enabled;

    char mode_copy[16], col_copy[8];
    snprintf(mode_copy, sizeof(mode_copy), "%s", s_state.led_mode);
    snprintf(col_copy, sizeof(col_copy), "%s", s_state.led_color);
    int br_copy = s_state.led_brightness;

    send_led_ipc(eff_enabled, disp_en, effect, (uint8_t)br_copy, 50, rgb);
    save_freedom_cfg_locked();
    pthread_mutex_unlock(&s_freedom_lock);

    applog(LOG_OP, "Freedom LED set: enabled=%d mode=%s color=#%s bright=%d%%",
           eff_enabled, mode_copy, col_copy, br_copy);
    return 0;
}

int freedom_set_display(bool enabled, int screen_id, int brightness, bool auto_rotate, int rotate_sec)
{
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

    int scr_copy = s_state.disp_screen;
    int br_copy = s_state.disp_brightness;
    bool rot_copy = s_state.disp_auto_rotate;

    send_display_ipc(enabled, scr_copy, br_copy);
    save_freedom_cfg_locked();
    pthread_mutex_unlock(&s_freedom_lock);

    applog(LOG_OP, "Freedom LCD set: on=%d screen=%d(mm=%u) bright=%d%% autorotate=%d",
           enabled, scr_copy, ui_screen_to_mm(scr_copy), br_copy, rot_copy);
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
    char prof_copy[16];
    snprintf(prof_copy, sizeof(prof_copy), "%s", s_state.profile_name);
    save_freedom_cfg_locked();
    pthread_mutex_unlock(&s_freedom_lock);

    if (info && info->enable[0] && info->cali_info[0].aging_finished) {
        if (mode <= info->maxmode[0] && mode != info->workmode[0]) {
            uint16_t type = (AVA_P_SET_SYS << 8) | AVA_P_SET_SYS_MODE;
            service_msg_data_send(type, &mode, sizeof(uint8_t));
            applog(LOG_OP, "Freedom Profile -> mode %d (%s)", mode, prof_copy);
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
    bool en_copy = s_state.dual_pool_enabled;
    char mode_copy[16];
    snprintf(mode_copy, sizeof(mode_copy), "%s", s_state.dual_pool_mode);
    int ratio_copy = s_state.dual_pool_ratio_pct;
    pthread_mutex_unlock(&s_freedom_lock);

    /* Ensure immediate work refresh on pool strategy switch */
    opt_work_update = true;
    applog(LOG_OP, "Freedom DualPool set: enabled=%d mode=%s ratio=%d%%",
           en_copy, mode_copy, ratio_copy);
    return 0;
}

void freedom_ext_tick(struct cgpu_info *avalon)
{
    if (!avalon || !avalon->device_data) return;
    struct avalon_info *info = (struct avalon_info *)avalon->device_data;
    if (!info->enable[0]) return; /* Wait until mm_miner IPC handshake finishes */

    time_t now = time(NULL);

    pthread_mutex_lock(&s_freedom_lock);

    /* 0. One-time hardware sync after boot once IPC & mm_miner are ready */
    if (!s_hw_synced) {
        s_hw_synced = true;
        uint32_t rgb = parse_hex_rgb(s_state.led_color);
        bool led_eff_en = s_state.led_enabled && (strcmp(s_state.led_mode, "off") != 0);
        uint8_t effect = led_mode_to_effect(s_state.led_mode, led_eff_en, &rgb);
        send_led_ipc(led_eff_en, s_state.disp_enabled, effect, (uint8_t)s_state.led_brightness, 50, rgb);
        send_display_ipc(s_state.disp_enabled, s_state.disp_screen, s_state.disp_brightness);
    }

    /* 1. Auto-Rotate ST7789 LCD Screens if enabled */
    if (s_state.disp_enabled && s_state.disp_auto_rotate) {
        if (now - s_last_disp_rot_ts >= s_state.disp_rotate_sec) {
            s_last_disp_rot_ts = now;
            s_state.disp_screen = (s_state.disp_screen + 1) % 4;
            uint16_t type = (AVA_P_SET_PERIPH << 8) | AVA_P_SET_PERIPH_LCD;
            uint16_t data[2] = { 2, ui_screen_to_mm(s_state.disp_screen) };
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
            send_led_ipc(true, s_state.disp_enabled, eff, (uint8_t)s_state.led_brightness, 50, rgb);
        }
    }

    /* 3. Autonomous Thermal Safety + Silicon Auto-Tuner (every 20 seconds) */
    if (info->cali_info[0].aging_finished && (now - s_last_autotune_ts >= 20)) {
        s_last_autotune_ts = now;
        int wall_w = info->power_info[0][6];
        int max_t = (int)info->miner[0].m_temp_summax;
        int out_t = info->outlet_temp[0];
        int cal_pout = (int)info->cali_info[0].param.max_pout;
        int psu_ceil = (cal_pout >= 50 && cal_pout <= 140) ? (cal_pout + 1) : 141;
        uint8_t cur_mode = info->workmode[0];
        int8_t cur_lvl = (int8_t)(info->worklvl[0] & 0xff);
        int8_t min_lvl = (int8_t)((info->worklvl[0] & 0x00ff0000) >> 16);
        int8_t max_lvl = (int8_t)((info->worklvl[0] & 0xff000000) >> 24);

        /* Always enforce hard thermal (chip 89C, outlet 90C) & GaN PD PSU safety ceiling */
        if (max_t >= 89 || out_t >= 90 || wall_w >= psu_ceil) {
            s_state.autotune_throttled = true;
            snprintf(s_state.autotune_reason, sizeof(s_state.autotune_reason),
                     "thermal/power guard (%dC/out:%dC, %dW/%dW)", max_t, out_t, wall_w, psu_ceil);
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
            double total_shares = (double)(total_accepted + total_rejected);
            double hw_err_pct = (total_shares > 10.0) ? ((double)hw_errors * 100.0 / total_shares) : 0.0;

            if (hw_err_pct > 2.5 || max_t >= 82 || out_t >= 84) {
                s_state.autotune_throttled = true;
                snprintf(s_state.autotune_reason, sizeof(s_state.autotune_reason),
                         "step-down (temp=%dC err=%.1f%%)", max_t, hw_err_pct);
                if (cur_lvl > min_lvl) {
                    int8_t next_lvl = cur_lvl - 1;
                    uint16_t type = (AVA_P_SET_SYS << 8) | AVA_P_SET_SYS_LEVEL;
                    service_msg_data_send(type, (uint8_t *)&next_lvl, sizeof(uint8_t));
                }
            } else if (max_t <= 74 && out_t < 80 && wall_w > 0 && wall_w <= (psu_ceil - 5) && hw_err_pct < 0.8) {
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
    out->split_active_pool = s_split_active_pool;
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

    char p0_url[256], p0_usr[160], p1_url[256], p1_usr[160];
    json_escape_str((p0 && p0->rpc_url) ? p0->rpc_url : "", p0_url, sizeof(p0_url));
    json_escape_str((p0 && p0->rpc_user) ? p0->rpc_user : "", p0_usr, sizeof(p0_usr));
    json_escape_str((p1 && p1->rpc_url) ? p1->rpc_url : "", p1_url, sizeof(p1_url));
    json_escape_str((p1 && p1->rpc_user) ? p1->rpc_user : "", p1_usr, sizeof(p1_usr));

    return (size_t)snprintf(buf, max_len,
        "{\n"
        "  \"device\": \"Canaan Avalon Nano 3S\",\n"
        "  \"firmware\": \"Freedom-OS-v0.4-SDKRefined\",\n"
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
        st.split_active_pool,
        p0_url, p0_usr,
        p0 ? p0->accepted : 0,
        p0 ? p0->rejected : 0,
        (p0 && p0->stratum_active) ? "mining" : "offline",
        p1_url, p1_usr,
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
