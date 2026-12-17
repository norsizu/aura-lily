/**
 * Wi-Fi LAN File Manager for RLCD TF card (/sdcard).
 */
#include "file_server.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "aura_config.h"
#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_netif_ip_addr.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "mdns.h"
#include "sd_card.h"
#include "wifi_manager.h"

static const char *TAG = "file_server";

#define FILE_SERVER_PORT            80
#define FILE_SERVER_CTRL_PORT       32769
#define FILE_SERVER_HTTPD_STACK     8192
#define FILE_SERVER_HTTPD_PRIO      4
#define FILE_SERVER_MAX_SOCKETS     4
#define FILE_SERVER_BUF_SIZE        (32 * 1024)
#define FILE_SERVER_BUF_FALLBACK    (8 * 1024)
#define FILE_SERVER_MAX_PATH        256
#define FILE_SERVER_MAX_NAME        112
#define FILE_SERVER_MAX_JSON_BODY   1024
#define FILE_SERVER_MAX_DEPTH       8
#define FILE_SERVER_BATCH_NAMES     16
#define FILE_SERVER_MDNS_HOST       "aura-rlcd"

extern const char file_manager_html_start[] asm("_binary_file_manager_html_start");
extern const char file_manager_html_end[] asm("_binary_file_manager_html_end");

static portMUX_TYPE s_info_lock = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_op_mutex = NULL;

static httpd_handle_t s_httpd = NULL;
static bool s_active = false;
static volatile bool s_stopping = false;
static bool s_needs_wifi = false;
static bool s_mdns_started = false;
static bool s_wifi_ps_adjusted = false;
static char s_url_ip[48] = {0};
static char s_url_mdns[40] = {0};
static uint32_t s_bytes_written = 0;
static uint8_t s_active_uploads = 0;
static int64_t s_last_activity_ms = 0;

static void ensure_op_mutex(void)
{
    if (!s_op_mutex) {
        SemaphoreHandle_t created = xSemaphoreCreateMutex();
        portENTER_CRITICAL(&s_info_lock);
        if (!s_op_mutex) {
            s_op_mutex = created;
            created = NULL;
        }
        portEXIT_CRITICAL(&s_info_lock);
        if (created) {
            vSemaphoreDelete(created);
        }
    }
}

static void touch_activity(void)
{
    int64_t now_ms = esp_timer_get_time() / 1000;
    portENTER_CRITICAL(&s_info_lock);
    s_last_activity_ms = now_ms;
    portEXIT_CRITICAL(&s_info_lock);
}

static void add_bytes_written(size_t bytes)
{
    int64_t now_ms = esp_timer_get_time() / 1000;
    portENTER_CRITICAL(&s_info_lock);
    s_bytes_written += (uint32_t)bytes;
    s_last_activity_ms = now_ms;
    portEXIT_CRITICAL(&s_info_lock);
}

static uint8_t *alloc_transfer_buf(size_t *out_size)
{
    uint8_t *buf = heap_caps_malloc(FILE_SERVER_BUF_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (buf) {
        *out_size = FILE_SERVER_BUF_SIZE;
        return buf;
    }
    buf = heap_caps_malloc(FILE_SERVER_BUF_FALLBACK, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (buf) {
        *out_size = FILE_SERVER_BUF_FALLBACK;
        return buf;
    }
    *out_size = 0;
    return NULL;
}

static esp_err_t send_json_obj(httpd_req_t *req, const char *status, cJSON *obj)
{
    char *body = cJSON_PrintUnformatted(obj);
    if (!body) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"oom\"}");
    }
    if (status) {
        httpd_resp_set_status(req, status);
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t ret = httpd_resp_sendstr(req, body);
    cJSON_free(body);
    return ret;
}

static esp_err_t send_json_ok(httpd_req_t *req)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"oom\"}");
    }
    cJSON_AddBoolToObject(root, "ok", true);
    esp_err_t ret = send_json_obj(req, "200 OK", root);
    cJSON_Delete(root);
    return ret;
}

static esp_err_t send_json_err(httpd_req_t *req, const char *status, const char *err_code)
{
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        httpd_resp_set_status(req, status ? status : "500 Internal Server Error");
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"internal\"}");
    }
    cJSON_AddBoolToObject(root, "ok", false);
    cJSON_AddStringToObject(root, "error", err_code ? err_code : "failed");
    esp_err_t ret = send_json_obj(req, status, root);
    cJSON_Delete(root);
    return ret;
}

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool url_decode_strict(const char *src, char *dst, size_t dst_size)
{
    if (!src || !dst || dst_size == 0) {
        return false;
    }
    size_t di = 0;
    for (size_t si = 0; src[si] != '\0'; ++si) {
        unsigned char ch = (unsigned char)src[si];
        if (ch == '%') {
            int hi = hex_val(src[si + 1]);
            int lo = (hi >= 0) ? hex_val(src[si + 2]) : -1;
            if (hi < 0 || lo < 0) {
                return false;
            }
            ch = (unsigned char)((hi << 4) | lo);
            si += 2;
        } else if (ch == '+') {
            ch = ' ';
        }
        if (ch == '\0' || ch < 0x20 || ch == 0x7F) {
            return false;
        }
        if (di + 1 >= dst_size) {
            return false;
        }
        dst[di++] = (char)ch;
    }
    dst[di] = '\0';
    return true;
}

typedef enum {
    QUERY_PARAM_OK = 0,
    QUERY_PARAM_MISSING,
    QUERY_PARAM_INVALID,
} query_param_status_t;

static query_param_status_t get_query_param_decoded(
    httpd_req_t *req,
    const char *key,
    char *out,
    size_t out_size
)
{
    if (!req || !key || !out || out_size == 0) {
        return QUERY_PARAM_INVALID;
    }
    out[0] = '\0';
    size_t qlen = httpd_req_get_url_query_len(req);
    if (qlen == 0) {
        return QUERY_PARAM_MISSING;
    }
    if (qlen >= 512) {
        return QUERY_PARAM_INVALID;
    }
    char query[512];
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) != ESP_OK) {
        return QUERY_PARAM_INVALID;
    }
    char encoded[512];
    esp_err_t qerr = httpd_query_key_value(query, key, encoded, sizeof(encoded));
    if (qerr == ESP_ERR_NOT_FOUND) {
        return QUERY_PARAM_MISSING;
    }
    if (qerr != ESP_OK) {
        return QUERY_PARAM_INVALID;
    }
    return url_decode_strict(encoded, out, out_size) ? QUERY_PARAM_OK : QUERY_PARAM_INVALID;
}

static bool has_forbidden_fat_chars(const char *s)
{
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
        if (*p < 0x20 || *p == 0x7F) return true;
        switch (*p) {
            case '\\':
            case '<':
            case '>':
            case ':':
            case '"':
            case '|':
            case '?':
            case '*':
                return true;
            default:
                break;
        }
    }
    return false;
}

/* Canonicalize any user path onto /sdcard (e.g. "/music/a.mp3" -> "/sdcard/music/a.mp3").
 * Rejects "..", backslashes, null/control bytes, and path escapes. */
static bool canonicalize_sdcard_path(
    const char *raw,
    char *full_out,
    size_t full_size,
    char *logical_out,
    size_t logical_size
)
{
    if (!full_out || full_size < sizeof(SD_MOUNT_POINT) + 2) {
        return false;
    }
    const char *input = (raw && raw[0]) ? raw : "/";
    if (has_forbidden_fat_chars(input)) {
        return false;
    }

    const size_t mount_len = strlen(SD_MOUNT_POINT);
    if (strncmp(input, SD_MOUNT_POINT, mount_len) == 0 &&
        (input[mount_len] == '\0' || input[mount_len] == '/')) {
        input += mount_len;
        if (input[0] == '\0') {
            input = "/";
        }
    }

    char logical[FILE_SERVER_MAX_PATH];
    size_t lpos = 0;
    logical[0] = '/';
    logical[1] = '\0';

    const char *p = input;
    while (*p != '\0') {
        while (*p == '/') p++;
        if (*p == '\0') break;
        const char *seg = p;
        while (*p != '\0' && *p != '/') p++;
        size_t slen = (size_t)(p - seg);

        if (slen == 1 && seg[0] == '.') {
            continue;
        }
        if (slen == 2 && seg[0] == '.' && seg[1] == '.') {
            return false;
        }
        if (lpos + 1 + slen >= sizeof(logical) ||
            mount_len + lpos + 1 + slen >= full_size) {
            return false;
        }
        logical[lpos++] = '/';
        memcpy(logical + lpos, seg, slen);
        lpos += slen;
        logical[lpos] = '\0';
    }

    if (lpos == 0) {
        snprintf(full_out, full_size, "%s", SD_MOUNT_POINT);
        if (logical_out && logical_size > 0) {
            snprintf(logical_out, logical_size, "/");
        }
    } else {
        int n = snprintf(full_out, full_size, "%s%s", SD_MOUNT_POINT, logical);
        if (n <= 0 || (size_t)n >= full_size) {
            return false;
        }
        if (logical_out && logical_size > 0) {
            snprintf(logical_out, logical_size, "%s", logical);
        }
    }
    return strncmp(full_out, SD_MOUNT_POINT, mount_len) == 0 &&
           (full_out[mount_len] == '\0' || full_out[mount_len] == '/');
}

static bool validate_leaf_name(const char *name)
{
    if (!name || !name[0]) {
        return false;
    }
    size_t len = strlen(name);
    if (len > FILE_SERVER_MAX_NAME) {
        return false;
    }
    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        return false;
    }
    if (strchr(name, '/') != NULL || has_forbidden_fat_chars(name)) {
        return false;
    }
    return true;
}

static bool is_sdcard_root(const char *full_path)
{
    return strcmp(full_path, SD_MOUNT_POINT) == 0;
}

static bool path_is_same_or_child(const char *parent, const char *candidate)
{
    size_t plen = strlen(parent);
    if (strncmp(candidate, parent, plen) != 0) {
        return false;
    }
    return candidate[plen] == '\0' || candidate[plen] == '/';
}

static esp_err_t read_json_body(httpd_req_t *req, cJSON **out_json)
{
    if (!req || !out_json) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_json = NULL;
    if (req->content_len <= 0 || req->content_len >= FILE_SERVER_MAX_JSON_BODY) {
        return ESP_ERR_INVALID_SIZE;
    }
    char buf[FILE_SERVER_MAX_JSON_BODY];
    int total = req->content_len;
    int offset = 0;
    while (offset < total) {
        int r = httpd_req_recv(req, buf + offset, total - offset);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (r <= 0) {
            return ESP_FAIL;
        }
        offset += r;
    }
    buf[offset] = '\0';
    cJSON *parsed = cJSON_ParseWithLength(buf, (size_t)offset);
    if (!parsed) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_json = parsed;
    return ESP_OK;
}

static esp_err_t copy_file_with_buf(
    const char *src_path,
    const char *dst_path,
    uint8_t *buf,
    size_t buf_size
)
{
    char part_path[FILE_SERVER_MAX_PATH * 2 + 8];
    int pn = snprintf(part_path, sizeof(part_path), "%s.part", dst_path);
    if (pn <= 0 || pn >= FILE_SERVER_MAX_PATH + 8) {
        return ESP_ERR_INVALID_SIZE;
    }

    FILE *src = fopen(src_path, "rb");
    if (!src) {
        return ESP_ERR_NOT_FOUND;
    }
    unlink(part_path);
    FILE *dst = fopen(part_path, "wb");
    if (!dst) {
        fclose(src);
        return ESP_FAIL;
    }

    esp_err_t err = ESP_OK;
    while (true) {
        if (s_stopping) {
            err = ESP_ERR_INVALID_STATE;
            break;
        }
        size_t nr = fread(buf, 1, buf_size, src);
        if (nr > 0) {
            if (fwrite(buf, 1, nr, dst) != nr) {
                err = ESP_FAIL;
                break;
            }
            touch_activity();
            vTaskDelay(1);
        }
        if (nr < buf_size) {
            if (ferror(src)) {
                err = ESP_FAIL;
            }
            break;
        }
    }

    if (err == ESP_OK) {
        if (fflush(dst) != 0 || fsync(fileno(dst)) != 0) {
            err = ESP_FAIL;
        }
    }
    if (fclose(dst) != 0 && err == ESP_OK) {
        err = ESP_FAIL;
    }
    fclose(src);

    if (err != ESP_OK) {
        unlink(part_path);
        return err;
    }
    if (rename(part_path, dst_path) != 0) {
        unlink(part_path);
        return ESP_FAIL;
    }
    return ESP_OK;
}

typedef struct {
    char names[FILE_SERVER_BATCH_NAMES][FILE_SERVER_MAX_NAME + 1];
    char child_src[FILE_SERVER_MAX_PATH * 2];
    char child_dst[FILE_SERVER_MAX_PATH * 2];
} dir_walk_frame_t;

static esp_err_t copy_recursive(
    const char *src_path,
    const char *dst_path,
    uint8_t *buf,
    size_t buf_size,
    int depth
)
{
    if (depth > FILE_SERVER_MAX_DEPTH) {
        return ESP_ERR_INVALID_SIZE;
    }
    struct stat src_st;
    struct stat dst_st;
    if (stat(src_path, &src_st) != 0) {
        return ESP_ERR_NOT_FOUND;
    }
    if (stat(dst_path, &dst_st) == 0) {
        return ESP_ERR_INVALID_STATE;
    }
    if (!S_ISDIR(src_st.st_mode)) {
        return copy_file_with_buf(src_path, dst_path, buf, buf_size);
    }

    if (mkdir(dst_path, 0775) != 0) {
        return ESP_FAIL;
    }

    /* Collect child names in bounded batches and close DIR* before recursing
     * so FatFs max_files=5 is never exhausted on nested folders. */
    dir_walk_frame_t *frame = calloc(1, sizeof(dir_walk_frame_t));
    if (!frame) {
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = ESP_OK;
    size_t skip = 0;
    while (true) {
        DIR *dir = opendir(src_path);
        if (!dir) {
            err = ESP_FAIL;
            break;
        }
        size_t seen = 0;
        size_t collected = 0;
        struct dirent *ent = NULL;
        while ((ent = readdir(dir)) != NULL) {
            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
                continue;
            }
            if (seen < skip) {
                seen++;
                continue;
            }
            seen++;
            size_t nlen = strlen(ent->d_name);
            if (nlen > FILE_SERVER_MAX_NAME) {
                continue;
            }
            memcpy(frame->names[collected], ent->d_name, nlen + 1);
            collected++;
            if (collected >= FILE_SERVER_BATCH_NAMES) {
                break;
            }
        }
        closedir(dir);

        if (collected == 0) {
            break;
        }
        skip += collected;

        for (size_t i = 0; i < collected; ++i) {
            int sn = snprintf(frame->child_src, sizeof(frame->child_src), "%s/%s", src_path, frame->names[i]);
            int dn = snprintf(frame->child_dst, sizeof(frame->child_dst), "%s/%s", dst_path, frame->names[i]);
            if (sn <= 0 || sn >= FILE_SERVER_MAX_PATH ||
                dn <= 0 || dn >= FILE_SERVER_MAX_PATH) {
                err = ESP_ERR_INVALID_SIZE;
                break;
            }
            err = copy_recursive(frame->child_src, frame->child_dst, buf, buf_size, depth + 1);
            if (err != ESP_OK) {
                break;
            }
            vTaskDelay(1);
        }
        if (err != ESP_OK || collected < FILE_SERVER_BATCH_NAMES) {
            break;
        }
    }

    free(frame);
    return err;
}

static esp_err_t delete_recursive(const char *path, int depth)
{
    if (depth > FILE_SERVER_MAX_DEPTH) {
        return ESP_ERR_INVALID_SIZE;
    }
    struct stat st;
    if (stat(path, &st) != 0) {
        return ESP_ERR_NOT_FOUND;
    }
    if (!S_ISDIR(st.st_mode)) {
        return (unlink(path) == 0) ? ESP_OK : ESP_FAIL;
    }

    dir_walk_frame_t *frame = calloc(1, sizeof(dir_walk_frame_t));
    if (!frame) {
        return ESP_ERR_NO_MEM;
    }

    esp_err_t err = ESP_OK;
    while (true) {
        DIR *dir = opendir(path);
        if (!dir) {
            err = ESP_FAIL;
            break;
        }
        size_t collected = 0;
        struct dirent *ent = NULL;
        while ((ent = readdir(dir)) != NULL && collected < FILE_SERVER_BATCH_NAMES) {
            if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
                continue;
            }
            size_t nlen = strlen(ent->d_name);
            if (nlen > FILE_SERVER_MAX_NAME) {
                continue;
            }
            memcpy(frame->names[collected], ent->d_name, nlen + 1);
            collected++;
        }
        closedir(dir);

        if (collected == 0) {
            break;
        }
        for (size_t i = 0; i < collected; ++i) {
            int cn = snprintf(frame->child_src, sizeof(frame->child_src), "%s/%s", path, frame->names[i]);
            if (cn <= 0 || cn >= FILE_SERVER_MAX_PATH) {
                err = ESP_ERR_INVALID_SIZE;
                break;
            }
            err = delete_recursive(frame->child_src, depth + 1);
            if (err != ESP_OK) {
                break;
            }
            vTaskDelay(1);
        }
        if (err != ESP_OK) {
            break;
        }
    }

    free(frame);
    if (err == ESP_OK && rmdir(path) != 0) {
        err = ESP_FAIL;
    }
    return err;
}

static esp_err_t replace_with_backup(const char *part_path, const char *target_path)
{
    struct stat st;
    bool had_existing = (stat(target_path, &st) == 0);
    if (!had_existing) {
        if (rename(part_path, target_path) == 0) {
            return ESP_OK;
        }
        return ESP_FAIL;
    }
    if (S_ISDIR(st.st_mode)) {
        return ESP_ERR_INVALID_STATE;
    }

    char bak_path[FILE_SERVER_MAX_PATH + FILE_SERVER_MAX_NAME + 12];
    int bn = snprintf(bak_path, sizeof(bak_path), "%s.bak", target_path);
    if (bn <= 0 || (size_t)bn >= sizeof(bak_path)) {
        return ESP_ERR_INVALID_SIZE;
    }
    unlink(bak_path);
    if (rename(target_path, bak_path) != 0) {
        return ESP_FAIL;
    }
    if (rename(part_path, target_path) != 0) {
        (void)rename(bak_path, target_path);
        return ESP_FAIL;
    }
    unlink(bak_path);
    return ESP_OK;
}

static esp_err_t root_get_handler(httpd_req_t *req)
{
    touch_activity();
    size_t html_len = (size_t)(file_manager_html_end - file_manager_html_start);
    if (html_len > 0 && file_manager_html_start[html_len - 1] == '\0') {
        html_len--;
    }
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, file_manager_html_start, (ssize_t)html_len);
}

static esp_err_t api_info_get_handler(httpd_req_t *req)
{
    touch_activity();
    file_server_info_t info;
    file_server_get_info(&info);

    bool mounted = sd_card_is_mounted();
    uint64_t total_bytes = 0;
    uint64_t free_bytes = 0;
    if (mounted) {
        (void)esp_vfs_fat_info(SD_MOUNT_POINT, &total_bytes, &free_bytes);
    }

    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return send_json_err(req, "500 Internal Server Error", "oom");
    }
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON_AddBoolToObject(root, "sd_mounted", mounted);
    cJSON_AddNumberToObject(root, "total_bytes", (double)total_bytes);
    cJSON_AddNumberToObject(root, "free_bytes", (double)free_bytes);
    cJSON_AddStringToObject(root, "url_ip", info.url_ip);
    cJSON_AddStringToObject(root, "url_mdns", info.url_mdns);
    cJSON_AddNumberToObject(root, "bytes_written", (double)info.bytes_written);
    cJSON_AddNumberToObject(root, "active_uploads", (double)info.active_uploads);

    esp_err_t ret = send_json_obj(req, "200 OK", root);
    cJSON_Delete(root);
    return ret;
}

static esp_err_t api_list_get_handler(httpd_req_t *req)
{
    touch_activity();
    if (!sd_card_is_mounted()) {
        return send_json_err(req, "503 Service Unavailable", "sd_not_mounted");
    }

    char raw_path[FILE_SERVER_MAX_PATH] = "/";
    query_param_status_t pst = get_query_param_decoded(req, "path", raw_path, sizeof(raw_path));
    if (pst == QUERY_PARAM_INVALID) {
        return send_json_err(req, "400 Bad Request", "invalid_path");
    }
    if (pst == QUERY_PARAM_MISSING) {
        snprintf(raw_path, sizeof(raw_path), "/");
    }

    char full_path[FILE_SERVER_MAX_PATH];
    char logical_path[FILE_SERVER_MAX_PATH];
    if (!canonicalize_sdcard_path(raw_path, full_path, sizeof(full_path),
                                  logical_path, sizeof(logical_path))) {
        return send_json_err(req, "400 Bad Request", "invalid_path");
    }

    DIR *dir = opendir(full_path);
    if (!dir) {
        return send_json_err(req, "404 Not Found", "dir_not_found");
    }

    cJSON *root = cJSON_CreateObject();
    cJSON *entries = root ? cJSON_AddArrayToObject(root, "entries") : NULL;
    if (!root || !entries) {
        closedir(dir);
        cJSON_Delete(root);
        return send_json_err(req, "500 Internal Server Error", "oom");
    }
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON_AddStringToObject(root, "path", logical_path);

    struct dirent *ent = NULL;
    while ((ent = readdir(dir)) != NULL) {
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0) {
            continue;
        }
        char child_path[FILE_SERVER_MAX_PATH * 2];
        int cn = snprintf(child_path, sizeof(child_path), "%s/%s", full_path, ent->d_name);
        if (cn <= 0 || cn >= FILE_SERVER_MAX_PATH) {
            continue;
        }

        struct stat st;
        bool is_dir = (ent->d_type == DT_DIR);
        uint64_t size = 0;
        if (stat(child_path, &st) == 0) {
            is_dir = S_ISDIR(st.st_mode);
            size = is_dir ? 0 : (uint64_t)st.st_size;
        }

        cJSON *item = cJSON_CreateObject();
        if (!item) continue;
        cJSON_AddStringToObject(item, "name", ent->d_name);
        cJSON_AddBoolToObject(item, "is_dir", is_dir);
        cJSON_AddNumberToObject(item, "size", (double)size);
        cJSON_AddItemToArray(entries, item);
    }
    closedir(dir);

    esp_err_t ret = send_json_obj(req, "200 OK", root);
    cJSON_Delete(root);
    return ret;
}

static esp_err_t api_upload_post_handler(httpd_req_t *req)
{
    touch_activity();
    if (!sd_card_is_mounted()) {
        return send_json_err(req, "503 Service Unavailable", "sd_not_mounted");
    }

    char ctype[96] = {0};
    if (httpd_req_get_hdr_value_str(req, "Content-Type", ctype, sizeof(ctype)) == ESP_OK &&
        strncasecmp(ctype, "multipart/form-data", 19) == 0) {
        return send_json_err(req, "415 Unsupported Media Type", "use_raw_binary_body");
    }

    char raw_dir[FILE_SERVER_MAX_PATH] = "/";
    query_param_status_t pst = get_query_param_decoded(req, "path", raw_dir, sizeof(raw_dir));
    if (pst == QUERY_PARAM_INVALID) {
        return send_json_err(req, "400 Bad Request", "invalid_path");
    }
    if (pst == QUERY_PARAM_MISSING) {
        snprintf(raw_dir, sizeof(raw_dir), "/");
    }

    char leaf_name[FILE_SERVER_MAX_NAME + 1] = {0};
    if (get_query_param_decoded(req, "name", leaf_name, sizeof(leaf_name)) != QUERY_PARAM_OK ||
        !validate_leaf_name(leaf_name)) {
        return send_json_err(req, "400 Bad Request", "invalid_name");
    }

    char dir_full[FILE_SERVER_MAX_PATH];
    if (!canonicalize_sdcard_path(raw_dir, dir_full, sizeof(dir_full), NULL, 0)) {
        return send_json_err(req, "400 Bad Request", "invalid_path");
    }

    struct stat dir_st;
    if (stat(dir_full, &dir_st) != 0 || !S_ISDIR(dir_st.st_mode)) {
        return send_json_err(req, "404 Not Found", "dir_not_found");
    }

    if (req->content_len > 0) {
        uint64_t free_bytes = 0;
        if (esp_vfs_fat_info(SD_MOUNT_POINT, NULL, &free_bytes) == ESP_OK &&
            free_bytes < (uint64_t)req->content_len) {
            return send_json_err(req, "507 Insufficient Storage", "insufficient_space");
        }
    }

    char target_path[FILE_SERVER_MAX_PATH + FILE_SERVER_MAX_NAME + 4];
    char part_path[FILE_SERVER_MAX_PATH + FILE_SERVER_MAX_NAME + 12];
    int tn = snprintf(target_path, sizeof(target_path), "%s/%s", dir_full, leaf_name);
    int pn = snprintf(part_path, sizeof(part_path), "%s.part", target_path);
    if (tn <= 0 || tn >= FILE_SERVER_MAX_PATH ||
        pn <= 0 || (size_t)pn >= sizeof(part_path)) {
        return send_json_err(req, "400 Bad Request", "path_too_long");
    }

    size_t buf_size = 0;
    uint8_t *buf = alloc_transfer_buf(&buf_size);
    if (!buf) {
        return send_json_err(req, "500 Internal Server Error", "oom");
    }

    unlink(part_path);
    FILE *fp = fopen(part_path, "wb");
    if (!fp) {
        free(buf);
        return send_json_err(req, "500 Internal Server Error", "open_failed");
    }

    portENTER_CRITICAL(&s_info_lock);
    s_active_uploads++;
    portEXIT_CRITICAL(&s_info_lock);

    esp_err_t err = ESP_OK;
    int remaining = req->content_len;
    size_t total_written = 0;
    size_t buffered = 0;

    while (remaining > 0) {
        if (s_stopping) {
            err = ESP_ERR_INVALID_STATE;
            break;
        }
        size_t space = buf_size - buffered;
        size_t to_read = ((size_t)remaining < space) ? (size_t)remaining : space;
        int r = httpd_req_recv(req, (char *)(buf + buffered), to_read);
        if (r == HTTPD_SOCK_ERR_TIMEOUT) {
            continue;
        }
        if (r <= 0) {
            err = ESP_FAIL;
            break;
        }
        buffered += (size_t)r;
        remaining -= r;
        touch_activity();

        /* Flush full 32 KB PSRAM blocks to FatFs for aligned multi-sector SDMMC writes. */
        if (buffered == buf_size || remaining == 0) {
            if (fwrite(buf, 1, buffered, fp) != buffered) {
                err = ESP_FAIL;
                break;
            }
            add_bytes_written(buffered);
            total_written += buffered;
            buffered = 0;
        }
    }

    if (err == ESP_OK && buffered > 0) {
        if (fwrite(buf, 1, buffered, fp) != buffered) {
            err = ESP_FAIL;
        } else {
            add_bytes_written(buffered);
            total_written += buffered;
        }
    }

    if (err == ESP_OK && (fflush(fp) != 0 || fsync(fileno(fp)) != 0)) {
        err = ESP_FAIL;
    }
    if (fclose(fp) != 0 && err == ESP_OK) {
        err = ESP_FAIL;
    }
    free(buf);

    if (err == ESP_OK) {
        err = replace_with_backup(part_path, target_path);
    }

    portENTER_CRITICAL(&s_info_lock);
    if (s_active_uploads > 0) {
        s_active_uploads--;
    }
    portEXIT_CRITICAL(&s_info_lock);

    if (err != ESP_OK) {
        unlink(part_path);
        ESP_LOGW(TAG, "Upload failed path=%s err=0x%x", target_path, err);
        return send_json_err(req, "500 Internal Server Error",
                             err == ESP_ERR_INVALID_STATE ? "aborted" : "write_failed");
    }

    ESP_LOGI(TAG, "Uploaded %s (%u bytes)", target_path, (unsigned)total_written);
    cJSON *root = cJSON_CreateObject();
    if (!root) {
        return send_json_err(req, "500 Internal Server Error", "oom");
    }
    cJSON_AddBoolToObject(root, "ok", true);
    cJSON_AddNumberToObject(root, "size", (double)total_written);
    esp_err_t ret = send_json_obj(req, "200 OK", root);
    cJSON_Delete(root);
    return ret;
}

static void url_encode_header_value(const char *src, char *dst, size_t dst_size)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t di = 0;
    for (size_t si = 0; src[si] != '\0'; ++si) {
        unsigned char c = (unsigned char)src[si];
        bool unreserved = isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~';
        if (unreserved) {
            if (di + 1 >= dst_size) break;
            dst[di++] = (char)c;
        } else {
            if (di + 3 >= dst_size) break;
            dst[di++] = '%';
            dst[di++] = hex[c >> 4];
            dst[di++] = hex[c & 0x0F];
        }
    }
    dst[di] = '\0';
}

static esp_err_t api_download_get_handler(httpd_req_t *req)
{
    touch_activity();
    if (!sd_card_is_mounted()) {
        return send_json_err(req, "503 Service Unavailable", "sd_not_mounted");
    }

    char raw_path[FILE_SERVER_MAX_PATH] = {0};
    if (get_query_param_decoded(req, "path", raw_path, sizeof(raw_path)) != QUERY_PARAM_OK) {
        return send_json_err(req, "400 Bad Request", "missing_path");
    }

    char full_path[FILE_SERVER_MAX_PATH];
    if (!canonicalize_sdcard_path(raw_path, full_path, sizeof(full_path), NULL, 0) ||
        is_sdcard_root(full_path)) {
        return send_json_err(req, "400 Bad Request", "invalid_path");
    }

    struct stat st;
    if (stat(full_path, &st) != 0 || S_ISDIR(st.st_mode)) {
        return send_json_err(req, "404 Not Found", "file_not_found");
    }

    FILE *fp = fopen(full_path, "rb");
    if (!fp) {
        return send_json_err(req, "500 Internal Server Error", "open_failed");
    }

    size_t buf_size = 0;
    uint8_t *buf = alloc_transfer_buf(&buf_size);
    if (!buf) {
        fclose(fp);
        return send_json_err(req, "500 Internal Server Error", "oom");
    }

    const char *base = strrchr(full_path, '/');
    base = base ? (base + 1) : full_path;
    char encoded_name[FILE_SERVER_MAX_NAME * 3 + 4];
    url_encode_header_value(base, encoded_name, sizeof(encoded_name));

    char disp[FILE_SERVER_MAX_NAME * 3 + 64];
    snprintf(disp, sizeof(disp), "attachment; filename*=UTF-8''%s", encoded_name);

    httpd_resp_set_type(req, "application/octet-stream");
    httpd_resp_set_hdr(req, "Content-Disposition", disp);
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    esp_err_t err = ESP_OK;
    while (true) {
        if (s_stopping) {
            err = ESP_ERR_INVALID_STATE;
            break;
        }
        size_t nr = fread(buf, 1, buf_size, fp);
        if (nr > 0) {
            if (httpd_resp_send_chunk(req, (const char *)buf, (ssize_t)nr) != ESP_OK) {
                err = ESP_FAIL;
                break;
            }
            touch_activity();
        }
        if (nr < buf_size) {
            if (ferror(fp)) {
                err = ESP_FAIL;
            }
            break;
        }
    }
    fclose(fp);
    free(buf);

    if (err == ESP_OK) {
        return httpd_resp_send_chunk(req, NULL, 0);
    }
    return err;
}

static esp_err_t api_mkdir_post_handler(httpd_req_t *req)
{
    touch_activity();
    if (!sd_card_is_mounted()) {
        return send_json_err(req, "503 Service Unavailable", "sd_not_mounted");
    }

    cJSON *body = NULL;
    if (read_json_body(req, &body) != ESP_OK) {
        return send_json_err(req, "400 Bad Request", "invalid_json");
    }
    const cJSON *path_item = cJSON_GetObjectItemCaseSensitive(body, "path");
    const char *raw_path = (cJSON_IsString(path_item)) ? path_item->valuestring : NULL;

    char full_path[FILE_SERVER_MAX_PATH];
    bool valid = raw_path && canonicalize_sdcard_path(raw_path, full_path, sizeof(full_path), NULL, 0) &&
                 !is_sdcard_root(full_path);
    cJSON_Delete(body);
    if (!valid) {
        return send_json_err(req, "400 Bad Request", "invalid_path");
    }

    if (mkdir(full_path, 0775) != 0) {
        if (errno == EEXIST) {
            return send_json_err(req, "409 Conflict", "already_exists");
        }
        return send_json_err(req, "500 Internal Server Error", "mkdir_failed");
    }
    return send_json_ok(req);
}

static esp_err_t api_delete_post_handler(httpd_req_t *req)
{
    touch_activity();
    if (!sd_card_is_mounted()) {
        return send_json_err(req, "503 Service Unavailable", "sd_not_mounted");
    }

    cJSON *body = NULL;
    if (read_json_body(req, &body) != ESP_OK) {
        return send_json_err(req, "400 Bad Request", "invalid_json");
    }
    const cJSON *path_item = cJSON_GetObjectItemCaseSensitive(body, "path");
    const char *raw_path = (cJSON_IsString(path_item)) ? path_item->valuestring : NULL;

    char full_path[FILE_SERVER_MAX_PATH];
    bool valid = raw_path && canonicalize_sdcard_path(raw_path, full_path, sizeof(full_path), NULL, 0) &&
                 !is_sdcard_root(full_path);
    cJSON_Delete(body);
    if (!valid) {
        return send_json_err(req, "400 Bad Request", "invalid_path");
    }

    esp_err_t err = delete_recursive(full_path, 0);
    if (err == ESP_ERR_NOT_FOUND) {
        return send_json_err(req, "404 Not Found", "not_found");
    }
    if (err != ESP_OK) {
        return send_json_err(req, "500 Internal Server Error", "delete_failed");
    }
    return send_json_ok(req);
}

static esp_err_t api_rename_post_handler(httpd_req_t *req)
{
    touch_activity();
    if (!sd_card_is_mounted()) {
        return send_json_err(req, "503 Service Unavailable", "sd_not_mounted");
    }

    cJSON *body = NULL;
    if (read_json_body(req, &body) != ESP_OK) {
        return send_json_err(req, "400 Bad Request", "invalid_json");
    }
    const cJSON *from_item = cJSON_GetObjectItemCaseSensitive(body, "from");
    const cJSON *to_item = cJSON_GetObjectItemCaseSensitive(body, "to");
    const char *raw_from = (cJSON_IsString(from_item)) ? from_item->valuestring : NULL;
    const char *raw_to = (cJSON_IsString(to_item)) ? to_item->valuestring : NULL;

    char src_path[FILE_SERVER_MAX_PATH];
    char dst_path[FILE_SERVER_MAX_PATH];
    bool valid = raw_from && raw_to &&
                 canonicalize_sdcard_path(raw_from, src_path, sizeof(src_path), NULL, 0) &&
                 canonicalize_sdcard_path(raw_to, dst_path, sizeof(dst_path), NULL, 0) &&
                 !is_sdcard_root(src_path) && !is_sdcard_root(dst_path) &&
                 !path_is_same_or_child(src_path, dst_path);
    cJSON_Delete(body);
    if (!valid) {
        return send_json_err(req, "400 Bad Request", "invalid_path");
    }

    struct stat st;
    if (stat(src_path, &st) != 0) {
        return send_json_err(req, "404 Not Found", "not_found");
    }
    if (stat(dst_path, &st) == 0) {
        return send_json_err(req, "409 Conflict", "already_exists");
    }
    if (rename(src_path, dst_path) != 0) {
        return send_json_err(req, "500 Internal Server Error", "rename_failed");
    }
    return send_json_ok(req);
}

static esp_err_t api_copy_post_handler(httpd_req_t *req)
{
    touch_activity();
    if (!sd_card_is_mounted()) {
        return send_json_err(req, "503 Service Unavailable", "sd_not_mounted");
    }

    cJSON *body = NULL;
    if (read_json_body(req, &body) != ESP_OK) {
        return send_json_err(req, "400 Bad Request", "invalid_json");
    }
    const cJSON *from_item = cJSON_GetObjectItemCaseSensitive(body, "from");
    const cJSON *to_item = cJSON_GetObjectItemCaseSensitive(body, "to");
    const char *raw_from = (cJSON_IsString(from_item)) ? from_item->valuestring : NULL;
    const char *raw_to = (cJSON_IsString(to_item)) ? to_item->valuestring : NULL;

    char src_path[FILE_SERVER_MAX_PATH];
    char dst_path[FILE_SERVER_MAX_PATH];
    bool valid = raw_from && raw_to &&
                 canonicalize_sdcard_path(raw_from, src_path, sizeof(src_path), NULL, 0) &&
                 canonicalize_sdcard_path(raw_to, dst_path, sizeof(dst_path), NULL, 0) &&
                 !is_sdcard_root(src_path) && !is_sdcard_root(dst_path) &&
                 !path_is_same_or_child(src_path, dst_path);
    cJSON_Delete(body);
    if (!valid) {
        return send_json_err(req, "400 Bad Request", "invalid_path");
    }

    size_t buf_size = 0;
    uint8_t *buf = alloc_transfer_buf(&buf_size);
    if (!buf) {
        return send_json_err(req, "500 Internal Server Error", "oom");
    }

    esp_err_t err = copy_recursive(src_path, dst_path, buf, buf_size, 0);
    free(buf);

    if (err == ESP_ERR_NOT_FOUND) {
        return send_json_err(req, "404 Not Found", "not_found");
    }
    if (err == ESP_ERR_INVALID_STATE) {
        return send_json_err(req, "409 Conflict", "already_exists");
    }
    if (err != ESP_OK) {
        return send_json_err(req, "500 Internal Server Error", "copy_failed");
    }
    return send_json_ok(req);
}

static esp_err_t register_routes(httpd_handle_t server)
{
    static const httpd_uri_t routes[] = {
        {.uri = "/", .method = HTTP_GET, .handler = root_get_handler, .user_ctx = NULL},
        {.uri = "/api/info", .method = HTTP_GET, .handler = api_info_get_handler, .user_ctx = NULL},
        {.uri = "/api/list", .method = HTTP_GET, .handler = api_list_get_handler, .user_ctx = NULL},
        {.uri = "/api/upload", .method = HTTP_POST, .handler = api_upload_post_handler, .user_ctx = NULL},
        {.uri = "/api/download", .method = HTTP_GET, .handler = api_download_get_handler, .user_ctx = NULL},
        {.uri = "/api/mkdir", .method = HTTP_POST, .handler = api_mkdir_post_handler, .user_ctx = NULL},
        {.uri = "/api/delete", .method = HTTP_POST, .handler = api_delete_post_handler, .user_ctx = NULL},
        {.uri = "/api/rename", .method = HTTP_POST, .handler = api_rename_post_handler, .user_ctx = NULL},
        {.uri = "/api/copy", .method = HTTP_POST, .handler = api_copy_post_handler, .user_ctx = NULL},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        esp_err_t err = httpd_register_uri_handler(server, &routes[i]);
        if (err != ESP_OK) {
            return err;
        }
    }
    return ESP_OK;
}

static bool get_sta_ip(esp_ip4_addr_t *out_ip)
{
    if (!wifi_manager_is_connected()) {
        return false;
    }
    esp_netif_t *sta = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (!sta) {
        return false;
    }
    esp_netif_ip_info_t ip_info = {0};
    if (esp_netif_get_ip_info(sta, &ip_info) != ESP_OK || ip_info.ip.addr == 0) {
        return false;
    }
    if (out_ip) {
        *out_ip = ip_info.ip;
    }
    return true;
}

static void start_mdns_advertisement(void)
{
    esp_err_t err = mdns_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mdns_init failed: 0x%x", err);
        return;
    }
    if (mdns_hostname_set(FILE_SERVER_MDNS_HOST) != ESP_OK) {
        ESP_LOGW(TAG, "mdns_hostname_set failed");
    }
    (void)mdns_instance_name_set("Aura RLCD File Manager");
    err = mdns_service_add("Aura RLCD File Manager", "_http", "_tcp", FILE_SERVER_PORT, NULL, 0);
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) {
        ESP_LOGW(TAG, "mdns_service_add failed: 0x%x", err);
    }
    s_mdns_started = true;
}

esp_err_t file_server_mode_start(void)
{
    ensure_op_mutex();
    xSemaphoreTake(s_op_mutex, portMAX_DELAY);

    if (s_active) {
        xSemaphoreGive(s_op_mutex);
        return ESP_OK;
    }

    portENTER_CRITICAL(&s_info_lock);
    s_stopping = false;
    s_bytes_written = 0;
    s_active_uploads = 0;
    s_last_activity_ms = esp_timer_get_time() / 1000;
    s_url_ip[0] = '\0';
    s_url_mdns[0] = '\0';
    s_needs_wifi = false;
    portEXIT_CRITICAL(&s_info_lock);

    esp_ip4_addr_t ip = {0};
    if (!get_sta_ip(&ip)) {
        portENTER_CRITICAL(&s_info_lock);
        s_active = true;
        s_needs_wifi = true;
        portEXIT_CRITICAL(&s_info_lock);
        ESP_LOGW(TAG, "File server waiting for Wi-Fi STA connection");
        xSemaphoreGive(s_op_mutex);
        return ESP_OK;
    }

    if (esp_wifi_set_ps(WIFI_PS_NONE) == ESP_OK) {
        s_wifi_ps_adjusted = true;
    }

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.server_port = FILE_SERVER_PORT;
    cfg.ctrl_port = FILE_SERVER_CTRL_PORT;
    cfg.stack_size = FILE_SERVER_HTTPD_STACK;
    cfg.task_priority = FILE_SERVER_HTTPD_PRIO;
    cfg.max_uri_handlers = 12;
    cfg.max_open_sockets = FILE_SERVER_MAX_SOCKETS;
    cfg.lru_purge_enable = true;
    cfg.recv_wait_timeout = 15;
    cfg.send_wait_timeout = 15;
    cfg.task_caps = (MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);

    esp_err_t err = httpd_start(&s_httpd, &cfg);
    if (err == ESP_ERR_HTTPD_TASK || err == ESP_ERR_HTTPD_ALLOC_MEM) {
        ESP_LOGW(TAG, "httpd_start internal task failed (0x%x), retrying stack in PSRAM", err);
        cfg.task_caps = (MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        err = httpd_start(&s_httpd, &cfg);
    }
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: 0x%x", err);
        if (s_wifi_ps_adjusted) {
            (void)esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
            s_wifi_ps_adjusted = false;
        }
        xSemaphoreGive(s_op_mutex);
        return err;
    }

    err = register_routes(s_httpd);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "register_routes failed: 0x%x", err);
        httpd_stop(s_httpd);
        s_httpd = NULL;
        if (s_wifi_ps_adjusted) {
            (void)esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
            s_wifi_ps_adjusted = false;
        }
        xSemaphoreGive(s_op_mutex);
        return err;
    }

    start_mdns_advertisement();

    portENTER_CRITICAL(&s_info_lock);
    snprintf(s_url_ip, sizeof(s_url_ip), "http://" IPSTR, IP2STR(&ip));
    snprintf(s_url_mdns, sizeof(s_url_mdns), "http://%s.local", FILE_SERVER_MDNS_HOST);
    s_active = true;
    s_needs_wifi = false;
    s_last_activity_ms = esp_timer_get_time() / 1000;
    portEXIT_CRITICAL(&s_info_lock);

    ESP_LOGI(TAG, "File server started: %s (%s)", s_url_ip, s_url_mdns);
    xSemaphoreGive(s_op_mutex);
    return ESP_OK;
}

esp_err_t file_server_mode_stop(void)
{
    ensure_op_mutex();
    xSemaphoreTake(s_op_mutex, portMAX_DELAY);

    s_stopping = true;

    if (s_mdns_started) {
        (void)mdns_service_remove("_http", "_tcp");
        mdns_free();
        s_mdns_started = false;
    }

    if (s_httpd) {
        httpd_stop(s_httpd);
        s_httpd = NULL;
    }

    if (s_wifi_ps_adjusted) {
        (void)esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
        s_wifi_ps_adjusted = false;
    }

    portENTER_CRITICAL(&s_info_lock);
    s_active = false;
    s_needs_wifi = false;
    s_active_uploads = 0;
    s_url_ip[0] = '\0';
    s_url_mdns[0] = '\0';
    portEXIT_CRITICAL(&s_info_lock);

    ESP_LOGI(TAG, "File server stopped");
    xSemaphoreGive(s_op_mutex);
    return ESP_OK;
}

bool file_server_mode_is_active(void)
{
    bool active;
    portENTER_CRITICAL(&s_info_lock);
    active = s_active;
    portEXIT_CRITICAL(&s_info_lock);
    return active;
}

void file_server_get_info(file_server_info_t *out)
{
    if (!out) {
        return;
    }
    int64_t now_ms = esp_timer_get_time() / 1000;
    portENTER_CRITICAL(&s_info_lock);
    memset(out, 0, sizeof(*out));
    out->active = s_active;
    out->needs_wifi = s_needs_wifi;
    strlcpy(out->url_ip, s_url_ip, sizeof(out->url_ip));
    strlcpy(out->url_mdns, s_url_mdns, sizeof(out->url_mdns));
    out->bytes_written = s_bytes_written;
    out->active_uploads = s_active_uploads;
    if (!s_active || s_active_uploads > 0 || s_last_activity_ms <= 0) {
        out->idle_ms = 0;
    } else {
        int64_t diff = now_ms - s_last_activity_ms;
        out->idle_ms = (diff > 0) ? (uint32_t)diff : 0;
    }
    portEXIT_CRITICAL(&s_info_lock);
}
