#ifndef _FREEDOM_EXT_H_
#define _FREEDOM_EXT_H_

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "miner.h"

#define FREEDOM_CFG_PATH "/data/userconfig/freedom_cfg.json"

typedef struct {
    bool dual_pool_enabled;
    char dual_pool_mode[16];     /* "split" or "failover" */
    int  dual_pool_ratio_pct;    /* 1..99 (Pool A share %) */

    char profile_name[16];       /* "low", "medium", "high", "autotune" */
    bool autotune_enabled;
    bool autotune_throttled;
    char autotune_reason[64];

    bool led_enabled;
    char led_mode[16];           /* "off", "static", "breathe", "blink", "rainbow", "status_sync" */
    char led_color[8];           /* 6-char hex RGB e.g. "F7931A" */
    int  led_brightness;         /* 0..100 */

    bool disp_enabled;
    int  disp_screen;            /* 0..3 UI index -> 1..3 mm_miner */
    int  disp_brightness;        /* 0..100 */
    bool disp_auto_rotate;
    int  disp_rotate_sec;
    int  split_active_pool;      /* 0 or 1 snapshot */
} freedom_state_t;

void freedom_ext_init(void);
void freedom_ext_tick(struct cgpu_info *avalon);
struct pool *freedom_select_pool_for_work(void);
bool freedom_should_rotate_split_work(int current_pool_no);

int freedom_set_profile(const char *profile_name);
int freedom_set_dualpool(bool enabled, const char *mode, int ratio_pct);
int freedom_set_led(bool enabled, const char *mode, const char *hex_rgb, int brightness);
int freedom_set_display(bool enabled, int screen_id, int brightness, bool auto_rotate, int rotate_sec);

size_t freedom_build_status_json(char *buf, size_t max_len);
size_t freedom_build_metrics_prom(char *buf, size_t max_len);
void freedom_get_state(freedom_state_t *out);

#endif /* _FREEDOM_EXT_H_ */
