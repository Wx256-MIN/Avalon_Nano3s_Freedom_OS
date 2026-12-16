/*
 * Nano3S Freedom OS v0.5 Extensions for Canaan Official cg_miner
 * Hardware-native implementation over mm_miner IPC, cgminer core & K230 EV_SND.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>
#include <unistd.h>
#include <fcntl.h>
#include <pthread.h>
#include <linux/input.h>
#include <jansson.h>

#include "miner.h"
#include "driver-avalon.h"
#include "mm_miner.h"
#include "poolcfg.h"
#include "logging.h"
#include "freedom_ext.h"

extern void service_msg_data_send(uint16_t type, uint8_t *p_data, uint16_t data_len);

#define VF_DWELL_SEC          15
#define WDT_STALL_THRESHOLD   300
#define WDT_COOLDOWN_SEC      3600
#define BEEPER_DEV_PATH       "/dev/input/event1"

static pthread_mutex_t s_freedom_lock = PTHREAD_MUTEX_INITIALIZER;
static freedom_state_t s_state = {
    .dual_pool_enabled    = false,
    .dual_pool_mode       = "failover",
    .dual_pool_ratio_pct  = 70,
    .profile_name         = "high",
    .autotune_enabled     = false,
    .autotune_throttled   = false,
    .autotune_reason      = "nominal",
    .fan_manual_pct       = -1,
    .target_watt_limit    = 140,
    .vf_target_mv         = 0,
    .vf_target_mhz        = 0,
    .pareto_best_j_th     = 0.0,
    .pareto_best_ths      = 0.0,
    .pareto_best_mv       = 0,
    .pareto_best_mhz      = 0,
    .led_enabled          = true,
    .led_mode             = "breathe",
    .led_color            = "F7931A",
    .led_brightness       = 75,
    .disp_enabled         = true,
    .disp_screen          = 0,
    .disp_brightness      = 85,
    .disp_auto_rotate     = false,
    .disp_rotate_sec      = 10,
    .split_active_pool    = 0,
    .sound_muted          = false,
    .sound_on_share       = false,
    .sound_on_block       = true,
    .sound_last_tune      = "idle",
    .watchdog_enabled     = true,
    .watchdog_stall_sec   = 0,
    .watchdog_last_reboot = 0,
    .watchdog_status      = "healthy",
};

static time_t   s_last_autotune_ts     = 0;
static time_t   s_last_vf_change_ts    = 0;
static time_t   s_last_split_switch_ts = 0;
static time_t   s_last_led_sync_ts     = 0;
static time_t   s_last_disp_rot_ts     = 0;
static time_t   s_pulse_until_ts       = 0;
static time_t   s_last_pulse_ts        = 0;
static time_t   s_last_progress_ts     = 0;
static int64_t  s_last_accepted        = 0;
static int64_t  s_last_blocks          = 0;
static uint32_t s_last_local_works     = 0;
static uint32_t s_split_slot_counter   = 0;
static int      s_split_active_pool    = 0;
static int      s_holiday_phase        = 0;
static bool     s_hw_synced            = false;
static bool     s_pulse_active         = false;

/* --- Piezo Buzzer Worker (/dev/input/event1 EV_SND / SND_TONE) --- */
typedef struct {
    uint16_t freq_hz;
    uint16_t dur_ms;
} buzz_note_t;

static pthread_mutex_t s_buzz_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  s_buzz_cond = PTHREAD_COND_INITIALIZER;
static char            s_buzz_pending[24] = {0};
static bool            s_buzz_stop = false;
static bool            s_buzz_thread_started = false;

static void write_tone_hz(int fd, int freq_hz)
{
    if (fd < 0) return;
    struct input_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = EV_SND;
    ev.code = SND_TONE;
    ev.value = freq_hz;
    ssize_t unused = write(fd, &ev, sizeof(ev));
    (void)unused;

    memset(&ev, 0, sizeof(ev));
    ev.type = EV_SYN;
    ev.code = SYN_REPORT;
    ev.value = 0;
    unused = write(fd, &ev, sizeof(ev));
    (void)unused;
}

static int lookup_tune_notes(const char *tune, buzz_note_t *out, int max_notes)
{
    static const buzz_note_t k_boot[]       = {{880, 70}, {1318, 100}};
    static const buzz_note_t k_chime[]      = {{1046, 65}, {1568, 110}};
    static const buzz_note_t k_high_diff[]  = {{880, 75}, {1175, 75}, {1568, 140}};
    static const buzz_note_t k_block[]      = {{523, 90}, {659, 90}, {784, 90}, {1046, 150}, {784, 90}, {1046, 280}};
    static const buzz_note_t k_alert[]      = {{600, 140}, {0, 70}, {420, 180}};

    const buzz_note_t *src = k_chime;
    int cnt = (int)(sizeof(k_chime) / sizeof(k_chime[0]));
    if (strcasecmp(tune, "boot") == 0) {
        src = k_boot; cnt = (int)(sizeof(k_boot) / sizeof(k_boot[0]));
    } else if (strcasecmp(tune, "high_diff") == 0) {
        src = k_high_diff; cnt = (int)(sizeof(k_high_diff) / sizeof(k_high_diff[0]));
    } else if (strcasecmp(tune, "block_found") == 0) {
        src = k_block; cnt = (int)(sizeof(k_block) / sizeof(k_block[0]));
    } else if (strcasecmp(tune, "alert") == 0) {
        src = k_alert; cnt = (int)(sizeof(k_alert) / sizeof(k_alert[0]));
    }
    if (cnt > max_notes) cnt = max_notes;
    memcpy(out, src, (size_t)cnt * sizeof(buzz_note_t));
    return cnt;
}

static void *buzzer_worker_thread(void *arg)
{
    (void)arg;
    pthread_detach(pthread_self());
    int fd = open(BEEPER_DEV_PATH, O_WRONLY | O_NONBLOCK);
    char local_tune[24];

    for (;;) {
        pthread_mutex_lock(&s_buzz_lock);
        while (s_buzz_pending[0] == '\0' && !s_buzz_stop) {
            pthread_cond_wait(&s_buzz_cond, &s_buzz_lock);
        }
        snprintf(local_tune, sizeof(local_tune), "%s", s_buzz_pending);
        s_buzz_pending[0] = '\0';
        bool do_stop = s_buzz_stop;
        s_buzz_stop = false;
        pthread_mutex_unlock(&s_buzz_lock);

        if (do_stop || strcmp(local_tune, "stop") == 0) {
            write_tone_hz(fd, 0);
            continue;
        }
        pthread_mutex_lock(&s_freedom_lock);
        bool muted = s_state.sound_muted;
        pthread_mutex_unlock(&s_freedom_lock);
        if (muted || fd < 0) {
            write_tone_hz(fd, 0);
            continue;
        }

        buzz_note_t notes[8];
        int n = lookup_tune_notes(local_tune, notes, 8);
        for (int i = 0; i < n; i++) {
            pthread_mutex_lock(&s_buzz_lock);
            bool interrupted = (s_buzz_stop || s_buzz_pending[0] != '\0');
            pthread_mutex_unlock(&s_buzz_lock);
            if (interrupted) break;
            write_tone_hz(fd, (int)notes[i].freq_hz);
            cgsleep_ms(notes[i].dur_ms);
        }
        write_tone_hz(fd, 0);
    }
    return NULL;
}

static void ensure_buzzer_started_locked(void)
{
    if (!s_buzz_thread_started) {
        pthread_t tid;
        if (pthread_create(&tid, NULL, buzzer_worker_thread, NULL) == 0)
            s_buzz_thread_started = true;
    }
}

int freedom_play_sound(const char *tune_name)
{
    if (!tune_name || !*tune_name) return -1;
    pthread_mutex_lock(&s_freedom_lock);
    snprintf(s_state.sound_last_tune, sizeof(s_state.sound_last_tune), "%s", tune_name);
    pthread_mutex_unlock(&s_freedom_lock);

    pthread_mutex_lock(&s_buzz_lock);
    ensure_buzzer_started_locked();
    if (strcasecmp(tune_name, "stop") == 0) {
        s_buzz_stop = true;
        s_buzz_pending[0] = '\0';
    } else {
        snprintf(s_buzz_pending, sizeof(s_buzz_pending), "%s", tune_name);
    }
    pthread_cond_signal(&s_buzz_cond);
    pthread_mutex_unlock(&s_buzz_lock);
    return 0;
}

/* --- Helpers --- */
static void json_escape_str(const char *src, char *dst, size_t dst_sz)
{
    size_t j = 0;
    if (!dst || dst_sz == 0) return;
    if (!src) { dst[0] = '\0'; return; }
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

    json_object_set_new(root, "dual_pool_enabled",   json_boolean(s_state.dual_pool_enabled));
    json_object_set_new(root, "dual_pool_mode",      json_string(s_state.dual_pool_mode));
    json_object_set_new(root, "dual_pool_ratio_pct", json_integer(s_state.dual_pool_ratio_pct));
    json_object_set_new(root, "profile_name",        json_string(s_state.profile_name));
    json_object_set_new(root, "autotune_enabled",    json_boolean(s_state.autotune_enabled));

    json_object_set_new(root, "fan_manual_pct",      json_integer(s_state.fan_manual_pct));
    json_object_set_new(root, "target_watt_limit",   json_integer(s_state.target_watt_limit));
    json_object_set_new(root, "vf_target_mv",        json_integer(s_state.vf_target_mv));
    json_object_set_new(root, "vf_target_mhz",       json_integer(s_state.vf_target_mhz));
    json_object_set_new(root, "pareto_best_j_th",    json_real(s_state.pareto_best_j_th));
    json_object_set_new(root, "pareto_best_ths",     json_real(s_state.pareto_best_ths));
    json_object_set_new(root, "pareto_best_mv",      json_integer(s_state.pareto_best_mv));
    json_object_set_new(root, "pareto_best_mhz",     json_integer(s_state.pareto_best_mhz));

    json_object_set_new(root, "led_enabled",         json_boolean(s_state.led_enabled));
    json_object_set_new(root, "led_mode",            json_string(s_state.led_mode));
    json_object_set_new(root, "led_color",           json_string(s_state.led_color));
    json_object_set_new(root, "led_brightness",      json_integer(s_state.led_brightness));

    json_object_set_new(root, "disp_enabled",        json_boolean(s_state.disp_enabled));
    json_object_set_new(root, "disp_screen",         json_integer(s_state.disp_screen));
    json_object_set_new(root, "disp_brightness",     json_integer(s_state.disp_brightness));
    json_object_set_new(root, "disp_auto_rotate",    json_boolean(s_state.disp_auto_rotate));
    json_object_set_new(root, "disp_rotate_sec",     json_integer(s_state.disp_rotate_sec));

    json_object_set_new(root, "sound_muted",         json_boolean(s_state.sound_muted));
    json_object_set_new(root, "sound_on_share",      json_boolean(s_state.sound_on_share));
    json_object_set_new(root, "sound_on_block",      json_boolean(s_state.sound_on_block));
    json_object_set_new(root, "watchdog_enabled",    json_boolean(s_state.watchdog_enabled));

    char *dump = json_dumps(root, JSON_INDENT(2));
    if (dump) {
        FILE *f = fopen(FREEDOM_CFG_PATH, "w");
        if (f) { fputs(dump, f); fclose(f); }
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
            if (total_pools >= 3 && pools[2]) pools[2]->quota = 0;
            adjust_quota_gcd();
        }
    } else {
        pool_strategy = POOL_FAILOVER;
        if (total_pools >= 2 && pools && pools[0] && pools[1]) {
            pools[0]->quota = 100;
            pools[1]->quota = 100;
            if (total_pools >= 3 && pools[2]) pools[2]->quota = 100;
            adjust_quota_gcd();
        }
    }
}

static time_t read_wdt_stamp(void)
{
    FILE *f = fopen(FREEDOM_WDT_STAMP, "r");
    if (!f) return 0;
    long long val = 0;
    if (fscanf(f, "%lld", &val) != 1) val = 0;
    fclose(f);
    return (time_t)val;
}

static void write_wdt_stamp(time_t ts)
{
    FILE *f = fopen(FREEDOM_WDT_STAMP, "w");
    if (!f) return;
    fprintf(f, "%lld\n", (long long)ts);
    fclose(f);
}

void freedom_ext_init(void)
{
    pthread_mutex_lock(&s_freedom_lock);
    json_error_t err;
    json_t *root = json_load_file(FREEDOM_CFG_PATH, 0, &err);
    if (root && json_is_object(root)) {
        json_t *v;
        if ((v = json_object_get(root, "dual_pool_enabled")))   s_state.dual_pool_enabled = json_is_true(v);
        if ((v = json_object_get(root, "dual_pool_mode")) && json_is_string(v))
            snprintf(s_state.dual_pool_mode, sizeof(s_state.dual_pool_mode), "%s", json_string_value(v));
        if ((v = json_object_get(root, "dual_pool_ratio_pct")) && json_is_integer(v)) {
            int r = (int)json_integer_value(v);
            if (r >= 1 && r <= 99) s_state.dual_pool_ratio_pct = r;
        }
        if ((v = json_object_get(root, "profile_name")) && json_is_string(v))
            snprintf(s_state.profile_name, sizeof(s_state.profile_name), "%s", json_string_value(v));
        if ((v = json_object_get(root, "autotune_enabled")))    s_state.autotune_enabled = json_is_true(v);

        if ((v = json_object_get(root, "fan_manual_pct")) && json_is_integer(v)) {
            int f = (int)json_integer_value(v);
            if (f == -1 || (f >= 15 && f <= 100)) s_state.fan_manual_pct = f;
        }
        if ((v = json_object_get(root, "target_watt_limit")) && json_is_integer(v)) {
            int w = (int)json_integer_value(v);
            if (w >= 45 && w <= 145) s_state.target_watt_limit = w;
        }
        if ((v = json_object_get(root, "vf_target_mv")) && json_is_integer(v)) {
            int mv = (int)json_integer_value(v);
            if (mv == 0 || (mv >= 3200 && mv <= 4000)) s_state.vf_target_mv = mv;
        }
        if ((v = json_object_get(root, "vf_target_mhz")) && json_is_integer(v)) {
            int mhz = (int)json_integer_value(v);
            if (mhz == 0 || (mhz >= 300 && mhz <= AVALON_DEFAULT_FREQUENCY_MAX)) s_state.vf_target_mhz = mhz;
        }
        if ((v = json_object_get(root, "pareto_best_j_th")) && json_is_number(v))
            s_state.pareto_best_j_th = json_number_value(v);
        if ((v = json_object_get(root, "pareto_best_ths")) && json_is_number(v))
            s_state.pareto_best_ths = json_number_value(v);
        if ((v = json_object_get(root, "pareto_best_mv")) && json_is_integer(v))
            s_state.pareto_best_mv = (int)json_integer_value(v);
        if ((v = json_object_get(root, "pareto_best_mhz")) && json_is_integer(v))
            s_state.pareto_best_mhz = (int)json_integer_value(v);

        if ((v = json_object_get(root, "led_enabled")))         s_state.led_enabled = json_is_true(v);
        if ((v = json_object_get(root, "led_mode")) && json_is_string(v))
            snprintf(s_state.led_mode, sizeof(s_state.led_mode), "%s", json_string_value(v));
        if ((v = json_object_get(root, "led_color")) && json_is_string(v))
            snprintf(s_state.led_color, sizeof(s_state.led_color), "%s", json_string_value(v));
        if ((v = json_object_get(root, "led_brightness")) && json_is_integer(v)) {
            int lb = (int)json_integer_value(v);
            if (lb >= 0 && lb <= 100) s_state.led_brightness = lb;
        }
        if ((v = json_object_get(root, "disp_enabled")))        s_state.disp_enabled = json_is_true(v);
        if ((v = json_object_get(root, "disp_screen")) && json_is_integer(v)) {
            int sc = (int)json_integer_value(v);
            if (sc >= 0 && sc <= 3) s_state.disp_screen = sc;
        }
        if ((v = json_object_get(root, "disp_brightness")) && json_is_integer(v)) {
            int db = (int)json_integer_value(v);
            if (db >= 0 && db <= 100) s_state.disp_brightness = db;
        }
        if ((v = json_object_get(root, "disp_auto_rotate")))    s_state.disp_auto_rotate = json_is_true(v);
        if ((v = json_object_get(root, "disp_rotate_sec")) && json_is_integer(v)) {
            int rs = (int)json_integer_value(v);
            if (rs >= 5 && rs <= 300) s_state.disp_rotate_sec = rs;
        }
        if ((v = json_object_get(root, "sound_muted")))         s_state.sound_muted = json_is_true(v);
        if ((v = json_object_get(root, "sound_on_share")))      s_state.sound_on_share = json_is_true(v);
        if ((v = json_object_get(root, "sound_on_block")))      s_state.sound_on_block = json_is_true(v);
        if ((v = json_object_get(root, "watchdog_enabled")))    s_state.watchdog_enabled = json_is_true(v);
    } else {
        save_freedom_cfg_locked();
    }
    if (root) json_decref(root);

    s_state.watchdog_last_reboot = read_wdt_stamp();
    s_last_progress_ts = time(NULL);
    s_last_accepted = total_accepted;
    s_last_blocks = found_blocks;
    apply_cgminer_pool_strategy_locked();
    pthread_mutex_unlock(&s_freedom_lock);

    applog(LOG_OP, "Freedom OS v0.5 (Mujina Edition) initialized");
}

/* --- Hardware IPC Helpers --- */
static void send_fan_ipc(int pct)
{
    int duty = (pct < 0) ? -1 : ((pct < 15) ? 15 : (pct > 100 ? 100 : pct));
    uint16_t type = (AVA_P_SET_PERIPH << 8) | AVA_P_SET_PERIPH_FAN;
    service_msg_data_send(type, (uint8_t *)&duty, sizeof(int));
}

static int send_volt_ipc_clamped(struct avalon_info *info, int mv)
{
    int lo = 3200, hi = 4000;
    if (info && info->power_info[0][7] >= 2800 && info->power_info[0][8] >= info->power_info[0][7]) {
        lo = info->power_info[0][7];
        hi = info->power_info[0][8];
    }
    if (mv < lo) mv = lo;
    if (mv > hi) mv = hi;
    uint16_t type = (AVA_P_SET_PERIPH << 8) | AVA_P_SET_PERIPH_VOLT;
    service_msg_data_send(type, (uint8_t *)&mv, sizeof(int));
    return mv;
}

static int send_pll_ipc_clamped(struct avalon_info *info, int mhz)
{
    if (mhz < 300) mhz = 300;
    if (mhz > AVALON_DEFAULT_FREQUENCY_MAX) mhz = AVALON_DEFAULT_FREQUENCY_MAX;
    uint8_t cnt = (info && info->miner_count[0] > 0) ? info->miner_count[0] : 1;
    uint16_t type = (AVA_P_SET_ASIC << 8) | AVA_P_SET_ASIC_PLL;
    for (uint8_t j = 0; j < cnt; j++) {
        asic_pll_setting pll;
        memset(&pll, 0, sizeof(pll));
        pll.miner_id = j;
        pll.asic_id = AVALON_ASIC_ID_BROADCAST;
        for (int k = 0; k < TOAST_PLL_COUNT; k++) {
            pll.freq[k] = (uint32_t)mhz;
            if (info) info->miner[0].set_freq[j].pll[k] = (uint16_t)mhz;
        }
        service_msg_data_send(type, (uint8_t *)&pll, sizeof(pll));
    }
    return mhz;
}

/* Dual-Pool Selection & Slice Rotation */
bool freedom_should_rotate_split_work(int current_pool_no)
{
    if (total_pools < 2 || !pools || !pools[0] || !pools[1])
        return false;
    time_t now = time(NULL);
    bool trigger = false;

    pthread_mutex_lock(&s_freedom_lock);
    if (s_state.dual_pool_enabled && strcmp(s_state.dual_pool_mode, "split") == 0) {
        if (!pools[0]->idle && !pools[1]->idle) {
            if (now - s_last_split_switch_ts >= 15) {
                s_last_split_switch_ts = now;
                s_split_slot_counter = (s_split_slot_counter + 1) % 100;
                int desired = ((int)s_split_slot_counter < s_state.dual_pool_ratio_pct) ? 0 : 1;
                if (desired != current_pool_no) {
                    s_split_active_pool = desired;
                    s_state.split_active_pool = desired;
                    trigger = true;
                }
            }
        }
    }
    pthread_mutex_unlock(&s_freedom_lock);
    return trigger;
}

struct pool *freedom_select_pool_for_work(void)
{
    struct pool *selected = current_pool();
    pthread_mutex_lock(&s_freedom_lock);
    if (s_state.dual_pool_enabled && strcmp(s_state.dual_pool_mode, "split") == 0 &&
        total_pools >= 2 && pools && pools[0] && pools[1] &&
        !pools[0]->idle && !pools[1]->idle) {
        selected = pools[s_split_active_pool ? 1 : 0];
    }
    pthread_mutex_unlock(&s_freedom_lock);
    return selected;
}

/*
 * mm_miner note (verified via disassembly of mmu_ledmode_dark & mmu_set_periph_ledday):
 * LED_MODE_DARK disables BOTH WS2812 LEDs and ST7789 LCD in mm_miner!
 * To turn OFF only the LED while leaving the LCD active, stay in LED_MODE_DAY
 * and send AVA_P_SET_PERIPH_LEDDAY with effect = LED_DARK (0).
 */
static void send_led_ipc(bool enabled, bool disp_enabled, uint8_t effect, uint8_t bright, uint32_t temper, uint32_t rgb)
{
    struct cgpu_info *cgpu = get_devices(0);
    struct avalon_info *info = cgpu ? (struct avalon_info *)cgpu->device_data : NULL;

    uint8_t ledmode = (!enabled && !disp_enabled) ? LED_MODE_DARK : LED_MODE_DAY;
    service_msg_data_send((AVA_P_SET_PERIPH << 8) | AVA_P_SET_PERIPH_LEDMODE, &ledmode, sizeof(ledmode));
    if (info) info->ledmode = ledmode;

    if (ledmode == LED_MODE_DAY) {
        ledinfo led;
        memset(&led, 0, sizeof(led));
        led.effect = enabled ? effect : LED_DARK;
        led.bright = enabled ? bright : 0;
        led.temper = temper;
        led.rgb    = enabled ? rgb : 0;
        service_msg_data_send((AVA_P_SET_PERIPH << 8) | AVA_P_SET_PERIPH_LEDDAY, (uint8_t *)&led, sizeof(led));
    }
}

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
    uint16_t data[2] = {0, (uint16_t)(enabled ? 1 : 0)};
    service_msg_data_send(type, (uint8_t *)data, sizeof(data));
    if (enabled) {
        data[0] = 2; data[1] = ui_screen_to_mm(screen_id);
        service_msg_data_send(type, (uint8_t *)data, sizeof(data));
        data[0] = 1; data[1] = (uint16_t)brightness;
        service_msg_data_send(type, (uint8_t *)data, sizeof(data));
    }
}

static uint32_t parse_hex_rgb(const char *hex)
{
    if (!hex) return 0xF7931A;
    if (hex[0] == '#') hex++;
    unsigned int r = 247, g = 147, b = 26;
    if (sscanf(hex, "%02x%02x%02x", &r, &g, &b) == 3)
        return ((r & 0xFF) << 16) | ((g & 0xFF) << 8) | (b & 0xFF);
    return 0xF7931A;
}

static uint8_t led_mode_to_effect(const char *mode_str, bool enabled, uint32_t *rgb_inout)
{
    if (!enabled || strcmp(mode_str, "off") == 0) return LED_DARK;
    if (strcmp(mode_str, "static") == 0)          return LED_LIGHTCONTINUE;
    if (strcmp(mode_str, "blink") == 0)           return LED_BLINK;
    if (strcmp(mode_str, "rainbow") == 0)         return LED_COLORCYCLE;
    if (strcmp(mode_str, "cylon") == 0)           return LED_EXTEND;
    if (strcmp(mode_str, "share_pulse") == 0)     return LED_LIGHTCONTINUE;
    if (strcmp(mode_str, "christmas") == 0)       { *rgb_inout = 0x10B981; return LED_SHRINK; }
    if (strcmp(mode_str, "halloween") == 0)       { *rgb_inout = 0xF97316; return LED_BREATH; }
    if (strcmp(mode_str, "status_sync") == 0)     { *rgb_inout = 0x10B981; return LED_LIGHTCONTINUE; }
    return LED_BREATH;
}

static uint8_t compute_resting_led_bright(const freedom_state_t *st)
{
    if (strcmp(st->led_mode, "share_pulse") == 0) {
        int dim = st->led_brightness / 4;
        return (uint8_t)(dim < 10 ? 10 : dim);
    }
    return (uint8_t)st->led_brightness;
}

int freedom_set_led(bool enabled, const char *mode, const char *hex_rgb, int brightness)
{
    pthread_mutex_lock(&s_freedom_lock);
    s_state.led_enabled = enabled;
    if (mode && *mode)
        snprintf(s_state.led_mode, sizeof(s_state.led_mode), "%s", mode);
    if (hex_rgb && strlen(hex_rgb) >= 6) {
        const char *h = (hex_rgb[0] == '#') ? hex_rgb + 1 : hex_rgb;
        snprintf(s_state.led_color, sizeof(s_state.led_color), "%.*s", 6, h);
    }
    if (brightness >= 0 && brightness <= 100)
        s_state.led_brightness = brightness;

    uint32_t rgb = parse_hex_rgb(s_state.led_color);
    bool eff_enabled = s_state.led_enabled && (strcmp(s_state.led_mode, "off") != 0);
    uint8_t effect = led_mode_to_effect(s_state.led_mode, eff_enabled, &rgb);
    uint8_t bright = compute_resting_led_bright(&s_state);
    bool disp_en = s_state.disp_enabled;
    s_pulse_active = false;
    save_freedom_cfg_locked();
    pthread_mutex_unlock(&s_freedom_lock);

    send_led_ipc(eff_enabled, disp_en, effect, bright, 50, rgb);
    return 0;
}

int freedom_set_display(bool enabled, int screen_id, int brightness, bool auto_rotate, int rotate_sec)
{
    pthread_mutex_lock(&s_freedom_lock);
    s_state.disp_enabled = enabled;
    if (screen_id >= 0 && screen_id <= 3) s_state.disp_screen = screen_id;
    if (brightness >= 0 && brightness <= 100) s_state.disp_brightness = brightness;
    s_state.disp_auto_rotate = auto_rotate;
    if (rotate_sec >= 5 && rotate_sec <= 300) s_state.disp_rotate_sec = rotate_sec;

    int scr_copy = s_state.disp_screen, br_copy = s_state.disp_brightness;
    uint32_t rgb = parse_hex_rgb(s_state.led_color);
    bool led_eff_en = s_state.led_enabled && (strcmp(s_state.led_mode, "off") != 0);
    uint8_t effect = led_mode_to_effect(s_state.led_mode, led_eff_en, &rgb);
    uint8_t led_br = compute_resting_led_bright(&s_state);
    save_freedom_cfg_locked();
    pthread_mutex_unlock(&s_freedom_lock);

    send_display_ipc(enabled, scr_copy, br_copy);
    if (enabled && !led_eff_en)
        send_led_ipc(false, true, LED_DARK, 0, 50, 0);
    else if (led_eff_en)
        send_led_ipc(true, enabled, effect, led_br, 50, rgb);
    return 0;
}

int freedom_set_profile(const char *profile_name)
{
    if (!profile_name || !*profile_name) return -1;
    struct cgpu_info *cgpu = get_devices(0);
    struct avalon_info *info = cgpu ? (struct avalon_info *)cgpu->device_data : NULL;
    uint8_t mode = WORK_MODE_HIGH;
    bool autotune = false;
    int target_w = 140;

    if (strcasecmp(profile_name, "low") == 0) {
        mode = WORK_MODE_LOW; target_w = 68;
    } else if (strcasecmp(profile_name, "medium") == 0 || strcasecmp(profile_name, "mid") == 0) {
        mode = WORK_MODE_MID; target_w = 100;
    } else if (strcasecmp(profile_name, "high") == 0) {
        mode = WORK_MODE_HIGH; target_w = 140;
    } else if (strcasecmp(profile_name, "quiet") == 0) {
        mode = WORK_MODE_LOW; autotune = true; target_w = 65;
    } else if (strcasecmp(profile_name, "efficient") == 0) {
        mode = WORK_MODE_MID; autotune = true; target_w = 95;
    } else if (strcasecmp(profile_name, "balanced") == 0) {
        mode = WORK_MODE_MID; autotune = true; target_w = 112;
    } else if (strcasecmp(profile_name, "maxhash") == 0) {
        mode = WORK_MODE_HIGH; autotune = true; target_w = 140;
    } else if (strcasecmp(profile_name, "autotune") == 0 || strcasecmp(profile_name, "pareto") == 0) {
        mode = WORK_MODE_HIGH; autotune = true; target_w = 138;
    } else {
        return -1;
    }

    pthread_mutex_lock(&s_freedom_lock);
    snprintf(s_state.profile_name, sizeof(s_state.profile_name), "%s", profile_name);
    s_state.autotune_enabled = autotune;
    s_state.autotune_throttled = false;
    s_state.target_watt_limit = target_w;
    s_state.vf_target_mv = 0;
    s_state.vf_target_mhz = 0;
    snprintf(s_state.autotune_reason, sizeof(s_state.autotune_reason),
             autotune ? "pareto target %dW" : "manual", target_w);
    save_freedom_cfg_locked();
    pthread_mutex_unlock(&s_freedom_lock);

    if (info && info->enable[0] && info->cali_info[0].aging_finished) {
        if (mode <= info->maxmode[0] && mode != info->workmode[0]) {
            service_msg_data_send((AVA_P_SET_SYS << 8) | AVA_P_SET_SYS_MODE, &mode, sizeof(uint8_t));
            applog(LOG_OP, "Freedom Profile -> mode %d (%s, cap %dW)", mode, profile_name, target_w);
        }
    }
    return 0;
}

int freedom_set_fan(int pct)
{
    if (pct != -1 && (pct < 15 || pct > 100)) return -1;
    struct cgpu_info *cgpu = get_devices(0);
    struct avalon_info *info = cgpu ? (struct avalon_info *)cgpu->device_data : NULL;

    pthread_mutex_lock(&s_freedom_lock);
    s_state.fan_manual_pct = pct;
    save_freedom_cfg_locked();
    pthread_mutex_unlock(&s_freedom_lock);

    if (info && info->enable[0])
        send_fan_ipc(pct);
    applog(LOG_OP, "Freedom Fan set -> %d%% (-1=auto)", pct);
    return 0;
}

int freedom_set_vf(int mv, int mhz)
{
    if (mv != 0 && (mv < 3200 || mv > 4000)) return -1;
    if (mhz != 0 && (mhz < 300 || mhz > AVALON_DEFAULT_FREQUENCY_MAX)) return -1;

    struct cgpu_info *cgpu = get_devices(0);
    struct avalon_info *info = cgpu ? (struct avalon_info *)cgpu->device_data : NULL;

    pthread_mutex_lock(&s_freedom_lock);
    s_state.vf_target_mv = mv;
    s_state.vf_target_mhz = mhz;
    if (mv > 0 || mhz > 0) {
        s_state.autotune_enabled = false;
        snprintf(s_state.profile_name, sizeof(s_state.profile_name), "custom");
        snprintf(s_state.autotune_reason, sizeof(s_state.autotune_reason),
                 "direct V/F %dmV/%dMHz", mv, mhz);
    }
    s_last_vf_change_ts = time(NULL);
    save_freedom_cfg_locked();
    pthread_mutex_unlock(&s_freedom_lock);

    if (info && info->enable[0] && info->cali_info[0].aging_finished) {
        if (mv > 0) send_volt_ipc_clamped(info, mv);
        if (mhz > 0) send_pll_ipc_clamped(info, mhz);
    }
    applog(LOG_OP, "Freedom Direct V/F -> %d mV, %d MHz", mv, mhz);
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

    opt_work_update = true;
    return 0;
}

int freedom_set_live_pools(const char *urls[3], const char *users[3], const char *passes[3], int count)
{
    if (count < 1 || count > POOL_VALID_NUM) return -1;
    if (!urls[0] || !urls[0][0] || !users[0] || !users[0][0]) return -1;

    struct poolcfg disk_cfg[POOL_VALID_NUM];
    memset(disk_cfg, 0, sizeof(disk_cfg));
    for (int i = 0; i < count; i++) {
        snprintf(disk_cfg[i].url, sizeof(disk_cfg[i].url), "%s", urls[i] ? urls[i] : "");
        snprintf(disk_cfg[i].user, sizeof(disk_cfg[i].user), "%s", users[i] ? users[i] : "");
        snprintf(disk_cfg[i].pass, sizeof(disk_cfg[i].pass), "%s", (passes[i] && passes[i][0]) ? passes[i] : "x");
    }
    cgminer_pools_set((uint8_t *)disk_cfg, POOL_VALID_NUM);

    /* Ensure pool slots 0..count-1 exist in live cgminer memory */
    while (total_pools < count) {
        if (!add_pool()) break;
    }

    int updated = (count < total_pools) ? count : total_pools;
    for (int i = 0; i < updated; i++) {
        struct pool *pool = pools[i];
        if (!pool) continue;
        bool has_entry = (disk_cfg[i].url[0] != '\0' && disk_cfg[i].user[0] != '\0');

        cg_wlock(&control_lock);
        if (pool->sockaddr_url) { free(pool->sockaddr_url); pool->sockaddr_url = NULL; pool->stratum_url = NULL; }
        if (pool->stratum_port) { free(pool->stratum_port); pool->stratum_port = NULL; }
        if (pool->rpc_url)      { free(pool->rpc_url); pool->rpc_url = NULL; }
        if (pool->rpc_user)     { free(pool->rpc_user); pool->rpc_user = NULL; }
        if (pool->rpc_pass)     { free(pool->rpc_pass); pool->rpc_pass = NULL; }
        if (pool->rpc_userpass) { free(pool->rpc_userpass); pool->rpc_userpass = NULL; }
        pool->has_stratum = false;
        pool->is_tls = false;

        if (has_entry) {
            char norm_url[MAX_LEN_URL + 20];
            if (!strstr(disk_cfg[i].url, "://"))
                snprintf(norm_url, sizeof(norm_url), "stratum+tcp://%s", disk_cfg[i].url);
            else
                snprintf(norm_url, sizeof(norm_url), "%s", disk_cfg[i].url);

            detect_stratum(pool, norm_url);
            if (!pool->rpc_url)
                pool->rpc_url = strdup(norm_url);
            pool->rpc_user = strdup(disk_cfg[i].user);
            pool->rpc_pass = strdup(disk_cfg[i].pass);
            size_t up_sz = strlen(pool->rpc_user) + strlen(pool->rpc_pass) + 2;
            pool->rpc_userpass = cgmalloc(up_sz);
            if (pool->rpc_userpass)
                snprintf(pool->rpc_userpass, up_sz, "%s:%s", pool->rpc_user, pool->rpc_pass);
            pool->removed = false;
            pool->enabled = POOL_ENABLED;
            pool->prio = i;
        } else {
            pool->rpc_url = strdup("");
            pool->rpc_user = strdup("");
            pool->rpc_pass = strdup("");
            pool->removed = true;
            pool->enabled = POOL_DISABLED;
        }
        cg_wunlock(&control_lock);

        suspend_stratum(pool);
        pool->idle = true;
    }

    pthread_mutex_lock(&s_freedom_lock);
    apply_cgminer_pool_strategy_locked();
    pthread_mutex_unlock(&s_freedom_lock);

    if (total_pools > 0 && pools && pools[0] && !pools[0]->removed)
        switch_pools(pools[0]);
    opt_work_update = true;
    applog(LOG_OP, "Freedom Live Pools applied cleanly (no reboot): P0=%s", disk_cfg[0].url);
    return 0;
}

int freedom_set_sound_cfg(bool muted, bool on_share, bool on_block)
{
    pthread_mutex_lock(&s_freedom_lock);
    s_state.sound_muted = muted;
    s_state.sound_on_share = on_share;
    s_state.sound_on_block = on_block;
    save_freedom_cfg_locked();
    pthread_mutex_unlock(&s_freedom_lock);
    if (muted) freedom_play_sound("stop");
    return 0;
}

/* --- Main Periodic Hardware + Telemetry + Watchdog Loop --- */
void freedom_ext_tick(struct cgpu_info *avalon)
{
    if (!avalon || !avalon->device_data) return;
    struct avalon_info *info = (struct avalon_info *)avalon->device_data;
    if (!info->enable[0]) return;

    time_t now = time(NULL);
    bool play_share_beep = false;
    bool play_block_beep = false;
    bool trigger_wdt_reboot = false;

    pthread_mutex_lock(&s_freedom_lock);

    /* 0. One-time hardware sync after boot once mm_miner IPC handshake completes */
    if (!s_hw_synced) {
        s_hw_synced = true;
        uint32_t rgb = parse_hex_rgb(s_state.led_color);
        bool led_eff_en = s_state.led_enabled && (strcmp(s_state.led_mode, "off") != 0);
        uint8_t effect = led_mode_to_effect(s_state.led_mode, led_eff_en, &rgb);
        send_led_ipc(led_eff_en, s_state.disp_enabled, effect, compute_resting_led_bright(&s_state), 50, rgb);
        send_display_ipc(s_state.disp_enabled, s_state.disp_screen, s_state.disp_brightness);
        if (s_state.fan_manual_pct >= 15)
            send_fan_ipc(s_state.fan_manual_pct);
        if (s_state.vf_target_mv >= 3200)
            send_volt_ipc_clamped(info, s_state.vf_target_mv);
        if (s_state.vf_target_mhz >= 300)
            send_pll_ipc_clamped(info, s_state.vf_target_mhz);
    }

    /* 1. Detect newly accepted shares / blocks (Stratum-Reactive triggers) */
    if (total_accepted > s_last_accepted) {
        s_last_accepted = total_accepted;
        s_last_progress_ts = now;
        if (s_state.led_enabled && strcmp(s_state.led_mode, "share_pulse") == 0 &&
            (now - s_last_pulse_ts >= 2)) {
            s_last_pulse_ts = now;
            s_pulse_until_ts = now + 2;
            s_pulse_active = true;
            uint32_t rgb = parse_hex_rgb(s_state.led_color);
            send_led_ipc(true, s_state.disp_enabled, LED_EXTEND, (uint8_t)s_state.led_brightness, 50, rgb);
        }
        if (s_state.sound_on_share && !s_state.sound_muted)
            play_share_beep = true;
    }
    if ((int64_t)found_blocks > s_last_blocks) {
        s_last_blocks = (int64_t)found_blocks;
        if (s_state.sound_on_block && !s_state.sound_muted)
            play_block_beep = true;
    }
    if (s_pulse_active && now >= s_pulse_until_ts) {
        s_pulse_active = false;
        uint32_t rgb = parse_hex_rgb(s_state.led_color);
        bool eff_en = s_state.led_enabled && (strcmp(s_state.led_mode, "off") != 0);
        uint8_t eff = led_mode_to_effect(s_state.led_mode, eff_en, &rgb);
        send_led_ipc(eff_en, s_state.disp_enabled, eff, compute_resting_led_bright(&s_state), 50, rgb);
    }

    /* 2. Auto-Rotate ST7789 LCD Screens */
    if (s_state.disp_enabled && s_state.disp_auto_rotate) {
        if (now - s_last_disp_rot_ts >= s_state.disp_rotate_sec) {
            s_last_disp_rot_ts = now;
            s_state.disp_screen = (s_state.disp_screen + 1) % 4;
            uint16_t data[2] = { 2, ui_screen_to_mm(s_state.disp_screen) };
            service_msg_data_send((AVA_P_SET_PERIPH << 8) | AVA_P_SET_PERIPH_LCD, (uint8_t *)data, sizeof(data));
        }
    }

    /* 3. Dynamic LED Modes (status_sync & holiday cycles every 3s) */
    if (!s_pulse_active && s_state.led_enabled && (now - s_last_led_sync_ts >= 3)) {
        if (strcmp(s_state.led_mode, "status_sync") == 0) {
            s_last_led_sync_ts = now;
            int max_temp = (int)info->miner[0].m_temp_summax;
            bool pool_ok = (total_pools > 0 && pools && pools[0] && pools[0]->stratum_active);
            uint32_t rgb = !pool_ok ? 0xEF4444 : (max_temp >= 80 ? 0xEF4444 : (max_temp >= 68 ? 0xF59E0B : 0x10B981));
            uint8_t eff = !pool_ok ? LED_BLINK : (max_temp >= 80 ? LED_LIGHTCONTINUE : (max_temp >= 68 ? LED_BREATH : LED_LIGHTCONTINUE));
            send_led_ipc(true, s_state.disp_enabled, eff, (uint8_t)s_state.led_brightness, 50, rgb);
        } else if (strcmp(s_state.led_mode, "christmas") == 0) {
            s_last_led_sync_ts = now;
            s_holiday_phase ^= 1;
            send_led_ipc(true, s_state.disp_enabled, LED_BREATH, (uint8_t)s_state.led_brightness, 50,
                         s_holiday_phase ? 0xEF4444 : 0x10B981);
        } else if (strcmp(s_state.led_mode, "halloween") == 0) {
            s_last_led_sync_ts = now;
            s_holiday_phase ^= 1;
            send_led_ipc(true, s_state.disp_enabled, LED_BREATH, (uint8_t)s_state.led_brightness, 50,
                         s_holiday_phase ? 0x9333EA : 0xF97316);
        }
    }

    /* 4. Dual-Axis Pareto Tuner + Proactive Thermal Guard + Slew-Rate Dwell */
    if (info->cali_info[0].aging_finished && (now - s_last_autotune_ts >= VF_DWELL_SEC)) {
        s_last_autotune_ts = now;
        int wall_w = info->power_info[0][6];
        int vout_mv = info->power_info[0][2];
        int max_t = (int)info->miner[0].m_temp_summax;
        int out_t = info->outlet_temp[0];
        double ghs = (double)info->miner[0].mhsspd / 1000.0;
        double ths = ghs / 1000.0;
        double eff = (ths > 0.2 && wall_w > 10) ? ((double)wall_w / ths) : 0.0;
        int cur_mhz = (int)info->miner[0].freq;

        int cal_pout = (int)info->cali_info[0].param.max_pout;
        int psu_ceil = (cal_pout >= 50 && cal_pout <= 140) ? (cal_pout + 1) : 141;
        int eff_ceil = (s_state.autotune_enabled && s_state.target_watt_limit < psu_ceil)
                       ? s_state.target_watt_limit : psu_ceil;

        /* Track historical Pareto efficiency peak on sustained hash */
        if (eff > 5.0 && eff < 80.0 && ths >= 1.5 &&
            (s_state.pareto_best_j_th <= 0.1 || eff + 0.15 < s_state.pareto_best_j_th)) {
            s_state.pareto_best_j_th = eff;
            s_state.pareto_best_ths  = ths;
            s_state.pareto_best_mv   = vout_mv;
            s_state.pareto_best_mhz  = cur_mhz;
            save_freedom_cfg_locked();
        }

        /* Proactive fan safety pre-ramp if hot even when manual fan is low */
        if (s_state.fan_manual_pct >= 15 && (max_t >= 83 || out_t >= 86)) {
            send_fan_ipc(100);
        }

        uint8_t cur_mode = info->workmode[0];
        int8_t cur_lvl = (int8_t)(info->worklvl[0] & 0xff);
        int8_t min_lvl = (int8_t)((info->worklvl[0] & 0x00ff0000) >> 16);
        int8_t max_lvl = (int8_t)((info->worklvl[0] & 0xff000000) >> 24);

        if (max_t >= 89 || out_t >= 90 || wall_w >= psu_ceil) {
            s_state.autotune_throttled = true;
            snprintf(s_state.autotune_reason, sizeof(s_state.autotune_reason),
                     "hard guard (%dC/out:%dC %dW/%dW)", max_t, out_t, wall_w, psu_ceil);
            if (cur_lvl > min_lvl) {
                int8_t next_lvl = cur_lvl - 1;
                service_msg_data_send((AVA_P_SET_SYS << 8) | AVA_P_SET_SYS_LEVEL, (uint8_t *)&next_lvl, sizeof(uint8_t));
            } else if (cur_mode > WORK_MODE_LOW) {
                uint8_t next_mode = cur_mode - 1;
                service_msg_data_send((AVA_P_SET_SYS << 8) | AVA_P_SET_SYS_MODE, &next_mode, sizeof(uint8_t));
            }
            s_last_vf_change_ts = now;
        } else if (s_state.autotune_enabled && (now - s_last_vf_change_ts >= VF_DWELL_SEC)) {
            double total_shares = (double)(total_accepted + total_rejected);
            double hw_err_pct = (total_shares > 10.0) ? ((double)hw_errors * 100.0 / total_shares) : 0.0;

            if (hw_err_pct > 2.5 || max_t >= 82 || out_t >= 84 || (wall_w > eff_ceil + 2)) {
                s_state.autotune_throttled = true;
                snprintf(s_state.autotune_reason, sizeof(s_state.autotune_reason),
                         "step-down (%dC %dW/%dW err=%.1f%%)", max_t, wall_w, eff_ceil, hw_err_pct);
                if (cur_lvl > min_lvl) {
                    int8_t next_lvl = cur_lvl - 1;
                    service_msg_data_send((AVA_P_SET_SYS << 8) | AVA_P_SET_SYS_LEVEL, (uint8_t *)&next_lvl, sizeof(uint8_t));
                    s_last_vf_change_ts = now;
                }
            } else if (max_t <= 74 && out_t < 80 && wall_w > 0 && wall_w <= (eff_ceil - 5) && hw_err_pct < 0.8) {
                s_state.autotune_throttled = false;
                snprintf(s_state.autotune_reason, sizeof(s_state.autotune_reason),
                         "pareto %s (%.1f J/TH, %dW)", s_state.profile_name, eff, wall_w);
                if (cur_lvl < max_lvl) {
                    int8_t next_lvl = cur_lvl + 1;
                    service_msg_data_send((AVA_P_SET_SYS << 8) | AVA_P_SET_SYS_LEVEL, (uint8_t *)&next_lvl, sizeof(uint8_t));
                    s_last_vf_change_ts = now;
                }
            } else {
                s_state.autotune_throttled = false;
                snprintf(s_state.autotune_reason, sizeof(s_state.autotune_reason),
                         "locked %.1f J/TH (%dC %dW)", eff, max_t, wall_w);
            }
        }
    }

    /* 5. Autonomous Stall Self-Healing Watchdog */
    if (info->miner[0].local_works != s_last_local_works || info->miner[0].mhsspd > 1000) {
        s_last_local_works = info->miner[0].local_works;
        s_last_progress_ts = now;
        s_state.watchdog_stall_sec = 0;
        snprintf(s_state.watchdog_status, sizeof(s_state.watchdog_status), "healthy");
    } else if (s_state.watchdog_enabled && info->cali_info[0].aging_finished && total_secs > 120.0) {
        bool pool_connected = (total_pools > 0 && pools && pools[0] && pools[0]->stratum_active);
        if (pool_connected) {
            s_state.watchdog_stall_sec = (int)(now - s_last_progress_ts);
            if (s_state.watchdog_stall_sec >= WDT_STALL_THRESHOLD) {
                if (now - s_state.watchdog_last_reboot >= WDT_COOLDOWN_SEC) {
                    s_state.watchdog_last_reboot = now;
                    snprintf(s_state.watchdog_status, sizeof(s_state.watchdog_status), "recovering");
                    write_wdt_stamp(now);
                    trigger_wdt_reboot = true;
                } else {
                    snprintf(s_state.watchdog_status, sizeof(s_state.watchdog_status), "cooldown");
                }
            } else if (s_state.watchdog_stall_sec >= 60) {
                snprintf(s_state.watchdog_status, sizeof(s_state.watchdog_status), "stalled");
            }
        }
    }

    pthread_mutex_unlock(&s_freedom_lock);

    if (play_block_beep)
        freedom_play_sound("block_found");
    else if (play_share_beep)
        freedom_play_sound("chime");

    if (trigger_wdt_reboot) {
        applog(LOG_ERR, "Freedom Watchdog: sustained 0-hashrate stall >= %ds, cooling fan 100%% and rebooting", WDT_STALL_THRESHOLD);
        send_fan_ipc(100);
        freedom_play_sound("alert");
        uint16_t reboot_delay = 3;
        service_msg_data_send((AVA_P_SET_SYS << 8) | AVA_P_SET_SYS_REBOOT, (uint8_t *)&reboot_delay, sizeof(uint16_t));
    }
}

void freedom_on_block_found(uint64_t block_diff)
{
    pthread_mutex_lock(&s_freedom_lock);
    s_state.last_block_diff = block_diff;
    pthread_mutex_unlock(&s_freedom_lock);
}

static void format_diff_str(uint64_t val, char *out, size_t sz)
{
    if (!out || sz == 0) return;
    if (val >= 1000000000000000ULL)      snprintf(out, sz, "%.2fP", (double)val / 1e15);
    else if (val >= 1000000000000ULL)    snprintf(out, sz, "%.2fT", (double)val / 1e12);
    else if (val >= 1000000000ULL)       snprintf(out, sz, "%.2fG", (double)val / 1e9);
    else if (val >= 1000000ULL)          snprintf(out, sz, "%.2fM", (double)val / 1e6);
    else if (val >= 1000ULL)             snprintf(out, sz, "%.1fK", (double)val / 1e3);
    else                                 snprintf(out, sz, "%" PRIu64, val);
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

    cg_rlock(&control_lock);
    uint64_t cur_best_diff = best_diff;
    cg_runlock(&control_lock);
    char best_fmt[24], last_blk_fmt[24];
    format_diff_str(cur_best_diff, best_fmt, sizeof(best_fmt));
    format_diff_str(st.last_block_diff, last_blk_fmt, sizeof(last_blk_fmt));

    double ghs_spd = info ? ((double)info->miner[0].mhsspd / 1000.0) : 0.0;
    double ths_spd = ghs_spd / 1000.0;
    int wall_w = info ? info->power_info[0][6] : 0;
    int vout = info ? info->power_info[0][2] : 0;
    int iout = info ? info->power_info[0][3] : 0;
    int vmin = (info && info->power_info[0][7] >= 2800) ? info->power_info[0][7] : 3200;
    int vmax = (info && info->power_info[0][8] >= vmin) ? info->power_info[0][8] : 4000;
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
    struct pool *p2 = (total_pools > 2 && pools) ? pools[2] : NULL;
    char p0_url[256], p0_usr[160], p1_url[256], p1_usr[160], p2_url[256], p2_usr[160];
    json_escape_str((p0 && p0->rpc_url) ? p0->rpc_url : "", p0_url, sizeof(p0_url));
    json_escape_str((p0 && p0->rpc_user) ? p0->rpc_user : "", p0_usr, sizeof(p0_usr));
    json_escape_str((p1 && p1->rpc_url) ? p1->rpc_url : "", p1_url, sizeof(p1_url));
    json_escape_str((p1 && p1->rpc_user) ? p1->rpc_user : "", p1_usr, sizeof(p1_usr));
    json_escape_str((p2 && p2->rpc_url) ? p2->rpc_url : "", p2_url, sizeof(p2_url));
    json_escape_str((p2 && p2->rpc_user) ? p2->rpc_user : "", p2_usr, sizeof(p2_usr));

    return (size_t)snprintf(buf, max_len,
        "{\n"
        "  \"device\": \"Canaan Avalon Nano 3S\",\n"
        "  \"firmware\": \"%s\",\n"
        "  \"profile\": \"%s\",\n"
        "  \"autotune\": {\"enabled\":%s,\"throttled\":%s,\"target_w\":%d,\"reason\":\"%s\"},\n"
        "  \"pareto\": {\"best_j_th\":%.1f,\"best_ths\":%.2f,\"best_mv\":%d,\"best_mhz\":%d},\n"
        "  \"vf\": {\"target_mv\":%d,\"target_mhz\":%d,\"vmin\":%d,\"vmax\":%d,\"fmin\":300,\"fmax\":%d},\n"
        "  \"fan\": {\"manual_pct\":%d,\"current_pct\":%d,\"rpm\":%d},\n"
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
        "  \"best_diff\": %" PRIu64 ",\n"
        "  \"best_diff_fmt\": \"%s\",\n"
        "  \"last_block_diff\": %" PRIu64 ",\n"
        "  \"last_block_diff_fmt\": \"%s\",\n"
        "  \"found_blocks\": %u,\n"
        "  \"uptime_sec\": %.0f,\n"
        "  \"ping_ms\": %d,\n"
        "  \"asics\": %s,\n"
        "  \"dual_pool\": {\n"
        "    \"enabled\": %s,\n"
        "    \"mode\": \"%s\",\n"
        "    \"ratio_pct\": %d,\n"
        "    \"active_pool\": %d,\n"
        "    \"primary\": {\"url\":\"%s\",\"worker\":\"%s\",\"shares_accepted\":%" PRId64 ",\"shares_rejected\":%" PRId64 ",\"status\":\"%s\"},\n"
        "    \"secondary\": {\"url\":\"%s\",\"worker\":\"%s\",\"shares_accepted\":%" PRId64 ",\"shares_rejected\":%" PRId64 ",\"status\":\"%s\"},\n"
        "    \"tertiary\": {\"url\":\"%s\",\"worker\":\"%s\",\"shares_accepted\":%" PRId64 ",\"shares_rejected\":%" PRId64 ",\"status\":\"%s\"}\n"
        "  },\n"
        "  \"led\": {\"enabled\":%s,\"mode\":\"%s\",\"color\":\"%s\",\"brightness_pct\":%d},\n"
        "  \"display\": {\"enabled\":%s,\"screen\":%d,\"brightness_pct\":%d,\"auto_rotate\":%s},\n"
        "  \"sound\": {\"muted\":%s,\"on_share\":%s,\"on_block\":%s,\"last_tune\":\"%s\"},\n"
        "  \"watchdog\": {\"enabled\":%s,\"stall_sec\":%d,\"last_reboot_ts\":%lld,\"status\":\"%s\"}\n"
        "}\n",
        FREEDOM_VERSION_STR, st.profile_name,
        st.autotune_enabled ? "true" : "false", st.autotune_throttled ? "true" : "false",
        st.target_watt_limit, st.autotune_reason,
        st.pareto_best_j_th, st.pareto_best_ths, st.pareto_best_mv, st.pareto_best_mhz,
        st.vf_target_mv, st.vf_target_mhz, vmin, vmax, AVALON_DEFAULT_FREQUENCY_MAX,
        st.fan_manual_pct, fan_pct, fan_rpm,
        freq, vout, iout, wall_w, max_t, inlet_t, outlet_t, fan_rpm, fan_pct,
        ths_spd, eff, total_accepted, total_rejected, hw_errors, cur_best_diff, best_fmt, st.last_block_diff, last_blk_fmt, found_blocks, total_secs,
        cgpu ? cgpu->share_ping : 0, asics_json,
        st.dual_pool_enabled ? "true" : "false", st.dual_pool_mode, st.dual_pool_ratio_pct, st.split_active_pool,
        p0_url, p0_usr, p0 ? p0->accepted : 0, p0 ? p0->rejected : 0, (p0 && p0->stratum_active) ? "mining" : "offline",
        p1_url, p1_usr, p1 ? p1->accepted : 0, p1 ? p1->rejected : 0,
        (p1 && p1->stratum_active) ? "mining" : (strcmp(st.dual_pool_mode, "failover") == 0 ? "standby" : "offline"),
        p2_url, p2_usr, p2 ? p2->accepted : 0, p2 ? p2->rejected : 0, (p2 && p2->stratum_active) ? "mining" : "standby",
        st.led_enabled ? "true" : "false", st.led_mode, st.led_color, st.led_brightness,
        st.disp_enabled ? "true" : "false", st.disp_screen, st.disp_brightness, st.disp_auto_rotate ? "true" : "false",
        st.sound_muted ? "true" : "false", st.sound_on_share ? "true" : "false", st.sound_on_block ? "true" : "false", st.sound_last_tune,
        st.watchdog_enabled ? "true" : "false", st.watchdog_stall_sec, (long long)st.watchdog_last_reboot, st.watchdog_status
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
    int fan_pct = info ? info->fan_pct[0] : 0;
    int64_t p0_acc = (total_pools > 0 && pools && pools[0]) ? pools[0]->accepted : 0;
    int64_t p1_acc = (total_pools > 1 && pools && pools[1]) ? pools[1]->accepted : 0;
    double eff = (ths > 0.05 && wall_w > 0) ? ((double)wall_w / ths) : 0.0;

    cg_rlock(&control_lock);
    uint64_t cur_best_diff = best_diff;
    cg_runlock(&control_lock);

    return (size_t)snprintf(buf, max_len,
        "# HELP miner_hashrate_ths Current Nano 3S hashrate in TH/s\n"
        "# TYPE miner_hashrate_ths gauge\n"
        "miner_hashrate_ths %.2f\n"
        "# HELP miner_power_watts Wall power draw in Watts\n"
        "# TYPE miner_power_watts gauge\n"
        "miner_power_watts %d\n"
        "# HELP miner_efficiency_j_th Power efficiency in Joules per TH\n"
        "# TYPE miner_efficiency_j_th gauge\n"
        "miner_efficiency_j_th %.1f\n"
        "# HELP miner_temperature_c Max ASIC die temperature in Celsius\n"
        "# TYPE miner_temperature_c gauge\n"
        "miner_temperature_c %d\n"
        "# HELP miner_fan_rpm Fan rotation speed\n"
        "# TYPE miner_fan_rpm gauge\n"
        "miner_fan_rpm %d\n"
        "# HELP miner_fan_pct Fan PWM duty percentage\n"
        "# TYPE miner_fan_pct gauge\n"
        "miner_fan_pct %d\n"
        "# HELP miner_shares_accepted Accepted shares total\n"
        "# TYPE miner_shares_accepted counter\n"
        "miner_shares_accepted %" PRId64 "\n"
        "# HELP miner_best_diff Highest share difficulty in current block round\n"
        "# TYPE miner_best_diff gauge\n"
        "miner_best_diff %" PRIu64 "\n"
        "# HELP miner_pool_shares_accepted Shares accepted per pool\n"
        "# TYPE miner_pool_shares_accepted counter\n"
        "miner_pool_shares_accepted{pool=\"primary\"} %" PRId64 "\n"
        "miner_pool_shares_accepted{pool=\"secondary\"} %" PRId64 "\n"
        "# HELP miner_dualpool_ratio_pct Primary pool split ratio percentage\n"
        "# TYPE miner_dualpool_ratio_pct gauge\n"
        "miner_dualpool_ratio_pct %d\n",
        ths, wall_w, eff, max_t, fan_rpm, fan_pct, total_accepted, cur_best_diff, p0_acc, p1_acc, st.dual_pool_ratio_pct
    );
}
