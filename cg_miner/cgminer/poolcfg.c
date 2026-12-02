
#include <stdio.h>
#include <unistd.h>
#include <string.h>
#include <jansson.h>
#include "poolcfg.h"
#include "logging.h"

static void copy_json_str_field(json_t *obj, const char *key, char *dst, size_t dst_sz)
{
    json_t *val = obj ? json_object_get(obj, key) : NULL;
    if (val && json_is_string(val) && json_string_value(val)) {
        snprintf(dst, dst_sz, "%s", json_string_value(val));
    } else {
        memset(dst, 0, dst_sz);
    }
}

static int pools_cfg_todefault(void)
{
    json_t *root, *params, *pools_obj;
    FILE *file;
    char tmp_buf[TMP_BUF_LEN] = {'\0'};
    root = json_object();
    if (!root) {
        applog(LOG_ERR, "func:pools_cfg_todefault Failed to create root JSON object");
        return -1;
    }
    params = json_object();
    if (!params) {
        applog(LOG_ERR, "func:pools_cfg_todefault Failed to create params JSON object");
        json_decref(root);
        return -1;
    }
    for (int i = 0; i < POOL_VALID_NUM; i++) {
        snprintf(tmp_buf, sizeof(tmp_buf), "pool%d", i);
        pools_obj = json_object();
        json_object_set_new(pools_obj, "url", json_string(""));
        json_object_set_new(pools_obj, "user", json_string(""));
        json_object_set_new(pools_obj, "pass", json_string(""));
        json_object_set_new(params, tmp_buf, pools_obj);
    }
    json_object_set_new(root, "pools", params);
    json_object_set_new(root, "standard", json_string("--lowmem --real-quiet"));
    char *jsonString = json_dumps(root, JSON_INDENT(2));
    if (!jsonString) {
        applog(LOG_ERR, "func:pools_cfg_todefault Unable to dump JSON string");
        json_decref(root);
        return -1;
    }
    file = fopen(FILENAME, "w");
    if (file) {
        fputs(jsonString, file);
        fclose(file);
    } else {
        applog(LOG_ERR, "func:pools_cfg_todefault Failed to open %s for writing", FILENAME);
    }
    free(jsonString);
    json_decref(root);
    return file ? 0 : -1;
}

void json_parse(struct cgicfg *cgi_info)
{
    json_t *json_pro = NULL;
    json_t *root = NULL;
    json_error_t error;
    char tmp_buf[TMP_BUF_LEN] = {'\0'};
    if (!cgi_info)
        return;

    root = json_load_file(FILENAME, 0, &error);
    if (!root) {
        applog(LOG_ERR, "func:json_parse Error: parsing JSON: %s", error.text);
        return;
    }
    if (!json_is_object(root)) {
        applog(LOG_ERR, "func:json_parse Error: JSON is not an object");
        json_decref(root);
        return;
    }
    json_pro = json_object_get(root, "pools");
    for (int i = 0; i < POOL_VALID_NUM; i++) {
        snprintf(tmp_buf, sizeof(tmp_buf), "pool%d", i);
        json_t *name_obj = json_pro ? json_object_get(json_pro, tmp_buf) : NULL;
        if (json_is_object(name_obj)) {
            copy_json_str_field(name_obj, "url", cgi_info->pools[i].url, sizeof(cgi_info->pools[i].url));
            copy_json_str_field(name_obj, "user", cgi_info->pools[i].user, sizeof(cgi_info->pools[i].user));
            copy_json_str_field(name_obj, "pass", cgi_info->pools[i].pass, sizeof(cgi_info->pools[i].pass));
        } else {
            memset(&cgi_info->pools[i], 0, sizeof(cgi_info->pools[i]));
        }
    }
    copy_json_str_field(root, "standard", cgi_info->standard, sizeof(cgi_info->standard));
    json_decref(root);
}

void cgminer_pools_set(uint8_t *pdata, uint8_t poolnum)
{
    struct poolcfg *cgminer_pool = (struct poolcfg *)pdata;
    struct cgicfg cgi_info = {0};
    FILE *file;
    json_t *root, *params, *pools_obj;
    if (!pdata)
        return;

    root = json_object();
    if (!root) {
        applog(LOG_ERR, "func:cgminer_pools_set Failed to create root JSON object");
        return;
    }
    params = json_object();
    if (!params) {
        applog(LOG_ERR, "func:cgminer_pools_set Failed to create params JSON object");
        json_decref(root);
        return;
    }
    char tmp_buf[TMP_BUF_LEN] = {'\0'};
    if (poolnum == POOL_VALID_NUM) {
        for (int i = 0; i < POOL_VALID_NUM; i++) {
            pools_obj = json_object();
            json_object_set_new(pools_obj, "url", json_string(cgminer_pool[i].url));
            json_object_set_new(pools_obj, "user", json_string(cgminer_pool[i].user));
            json_object_set_new(pools_obj, "pass", json_string(cgminer_pool[i].pass));
            snprintf(tmp_buf, sizeof(tmp_buf), "pool%d", i);
            json_object_set_new(params, tmp_buf, pools_obj);
        }
    } else {
        json_parse(&cgi_info);
        for (int i = 0; i < POOL_VALID_NUM; i++) {
            const struct poolcfg *src = (i == poolnum) ? cgminer_pool : &cgi_info.pools[i];
            pools_obj = json_object();
            json_object_set_new(pools_obj, "url", json_string(src->url));
            json_object_set_new(pools_obj, "user", json_string(src->user));
            json_object_set_new(pools_obj, "pass", json_string(src->pass));
            snprintf(tmp_buf, sizeof(tmp_buf), "pool%d", i);
            json_object_set_new(params, tmp_buf, pools_obj);
        }
    }
    json_object_set_new(root, "pools", params);
    json_object_set_new(root, "standard", json_string("--lowmem --real-quiet"));
    char *jsonString = json_dumps(root, JSON_INDENT(2));
    if (!jsonString) {
        applog(LOG_ERR, "func:cgminer_pools_set Unable to dump JSON string");
        json_decref(root);
        return;
    }
    file = fopen(FILENAME, "w");
    if (file) {
        fputs(jsonString, file);
        fclose(file);
    } else {
        applog(LOG_ERR, "func:cgminer_pools_set Failed to open %s for writing", FILENAME);
    }
    free(jsonString);
    json_decref(root);
}

void cgminer_pools_get(struct cgicfg *cgi_info)
{
    json_parse(cgi_info);
}

int pools_cfg_assemble(void)
{
    json_t *json;
    json_error_t error;
    json = json_load_file(FILENAME, 0, &error);
    if (!json) {
        applog(LOG_INFO, "pools_cfg_assemble Error parsing JSON: %s ,pools set empty", error.text);
        pools_cfg_todefault();
        return 1;
    }
    json_decref(json);
    return 0;
}

void pools_cfg_init(void)
{
    if (access(FILENAME, 0) < 0) {
        applog(LOG_INFO, "pools config file not exist,pools set empty");
        pools_cfg_todefault();
    } else {
        pools_cfg_assemble();
    }
}
