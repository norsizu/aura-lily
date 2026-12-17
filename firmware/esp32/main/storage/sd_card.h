/**
 * SD 卡管理
 */
#pragma once
#include <stdint.h>
#include <stdbool.h>
#include "esp_err.h"
#include "sdmmc_cmd.h"

/* A small, allocation-free snapshot used by the WebSocket capability report.
 * The music player is still the authority for actual playback; this only
 * explains why playback is or is not available before an action is attempted.
 */
typedef struct {
    bool sd_mounted;
    bool music_dir_exists;
    uint16_t music_file_count;
} sd_card_music_status_t;

#define SD_CARD_MUSIC_LIST_MAX_FILES 5
#define SD_CARD_MUSIC_FILE_NAME_MAX_LEN 64

/* Bounded listing for candidate action receipts. This is not a general file
 * browser: only supported audio files under /music are exposed. */
typedef struct {
    sd_card_music_status_t status;
    uint16_t listed_file_count;
    char files[SD_CARD_MUSIC_LIST_MAX_FILES][SD_CARD_MUSIC_FILE_NAME_MAX_LEN];
} sd_card_music_listing_t;

esp_err_t sd_card_init(void);
bool sd_card_is_mounted(void);
sdmmc_card_t *sd_card_get_card(void);
esp_err_t sd_card_unmount(void);
esp_err_t sd_card_get_capacity(uint64_t *total_bytes, uint64_t *free_bytes);
void sd_card_get_music_status(sd_card_music_status_t *status);
void sd_card_list_music_files(sd_card_music_listing_t *listing);
