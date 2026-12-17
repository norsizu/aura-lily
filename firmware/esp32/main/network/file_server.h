/**
 * Wi-Fi LAN File Manager for RLCD TF card (/sdcard).
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool active;
    bool needs_wifi;
    char url_ip[48];
    char url_mdns[40];
    uint32_t bytes_written;
    uint8_t active_uploads;
    uint32_t idle_ms;
} file_server_info_t;

esp_err_t file_server_mode_start(void);
esp_err_t file_server_mode_stop(void);
bool file_server_mode_is_active(void);
void file_server_get_info(file_server_info_t *out);

#ifdef __cplusplus
}
#endif
