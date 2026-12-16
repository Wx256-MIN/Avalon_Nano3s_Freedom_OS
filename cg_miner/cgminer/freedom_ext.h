#ifndef _FREEDOM_EXT_H_
#define _FREEDOM_EXT_H_

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include <time.h>
#include "miner.h"

#define FREEDOM_CFG_PATH      "/data/userconfig/freedom_cfg.json"
#define FREEDOM_WDT_STAMP     "/data/userconfig/last_wdt_reboot"
#define FREEDOM_VERSION_STR   "Freedom-OS-v0.5-MujinaEdition"

typedef struct {
    bool dual_pool_enabled;
    char dual_pool_mode[16];     /* "split" or "failover" */
    int  dual_pool_ratio_pct;    /* 1..99 (Pool A share %) */

    char profile_name[16];       /* "low", "medium", "high", "autotune", "quiet", "efficient", "balanced", "maxhash", "pareto", "custom" */
    bool autotune_enabled;
    bool autotune_throttled;
    char autotune_reason[64];

    /* v0.5 Manual Fan + Direct V/F + Pareto Optimization */
    int  fan_manual_pct;         /* -1 = Auto PID, 15..100 = manual duty % */
    int  target_watt_limit;      /* 45..141 (auto-tune power envelope) */
    int  vf_target_mv;           /* 0 = auto, or 3200..4000 */
    int  vf_target_mhz;          /* 0 = auto, or 300..1195 */
    double pareto_best_j_th;
    double pareto_best_ths;
    int  pareto_best_mv;
    int  pareto_best_mhz;

    /* v0.5 Stratum-Reactive LED Engine */
    bool led_enabled;
    char led_mode[24];           /* "off", "static", "breathe", "blink", "rainbow", "status_sync", "share_pulse", "cylon", "christmas", "halloween" */
    char led_color[8];           /* 6-char hex RGB e.g. "F7931A" */
    int  led_brightness;         /* 0..100 */

    /* ST7789 LCD Display */
    bool disp_enabled;
    int  disp_screen;            /* 0..3 UI index -> 1..3 mm_miner */
    int  disp_brightness;        /* 0..100 */
    bool disp_auto_rotate;
    int  disp_rotate_sec;
    int  split_active_pool;      /* 0 or 1 snapshot */

    /* v0.5 Piezo Buzzer & Self-Healing Watchdog */
    bool sound_muted;
    bool sound_on_share;
    bool sound_on_block;
    char sound_last_tune[24];

    bool watchdog_enabled;
    int  watchdog_stall_sec;
    time_t watchdog_last_reboot;
    char watchdog_status[32];

    uint64_t last_block_diff;
} freedom_state_t;

void freedom_ext_init(void);
void freedom_ext_tick(struct cgpu_info *avalon);
void freedom_on_block_found(uint64_t block_diff);
struct pool *freedom_select_pool_for_work(void);
bool freedom_should_rotate_split_work(int current_pool_no);

int freedom_set_profile(const char *profile_name);
int freedom_set_fan(int pct);
int freedom_set_vf(int mv, int mhz);
int freedom_set_dualpool(bool enabled, const char *mode, int ratio_pct);
int freedom_set_live_pools(const char *urls[3], const char *users[3], const char *passes[3], int count);
int freedom_set_led(bool enabled, const char *mode, const char *hex_rgb, int brightness);
int freedom_set_display(bool enabled, int screen_id, int brightness, bool auto_rotate, int rotate_sec);
int freedom_play_sound(const char *tune_name);
int freedom_set_sound_cfg(bool muted, bool on_share, bool on_block);

size_t freedom_build_status_json(char *buf, size_t max_len);
size_t freedom_build_metrics_prom(char *buf, size_t max_len);
void freedom_get_state(freedom_state_t *out);

#endif /* _FREEDOM_EXT_H_ */
