/**
 * SD 卡挂载 (SDMMC 1-bit 模式，线程安全)
 */
#include "sd_card.h"
#include "aura_config.h"
#include "audio/music_library.h"
#include "esp_vfs_fat.h"
#include "sdmmc_cmd.h"
#include "driver/sdmmc_host.h"
#include "driver/gpio.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include <dirent.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

static const char *TAG = "sdcard";
static bool s_mounted = false;
static sdmmc_card_t *s_card = NULL;
static SemaphoreHandle_t s_sd_mutex = NULL;
static portMUX_TYPE s_sd_mutex_spinlock = portMUX_INITIALIZER_UNLOCKED;

static SemaphoreHandle_t sd_card_mutex(void)
{
    if (!s_sd_mutex) {
        SemaphoreHandle_t created = xSemaphoreCreateMutex();
        portENTER_CRITICAL(&s_sd_mutex_spinlock);
        if (!s_sd_mutex) {
            s_sd_mutex = created;
            created = NULL;
        }
        portEXIT_CRITICAL(&s_sd_mutex_spinlock);
        if (created) {
            vSemaphoreDelete(created);
        }
    }
    return s_sd_mutex;
}

static bool sd_card_entry_is_dir(const char *parent_path, const struct dirent *entry)
{
    if (!entry) {
        return false;
    }
    if (entry->d_type == DT_DIR) {
        return true;
    }
    if (entry->d_type == DT_REG) {
        return false;
    }
    char full_path[256];
    int n = snprintf(full_path, sizeof(full_path), "%s/%s", parent_path, entry->d_name);
    if (n < 0 || n >= (int)sizeof(full_path)) {
        return false;
    }
    struct stat st = {0};
    return (stat(full_path, &st) == 0) && S_ISDIR(st.st_mode);
}

static void sd_card_scan_music_locked(sd_card_music_status_t *status,
                                      sd_card_music_listing_t *listing)
{
    if (status) {
        memset(status, 0, sizeof(*status));
        status->sd_mounted = s_mounted;
    }
    if (listing) {
        memset(listing, 0, sizeof(*listing));
        listing->status.sd_mounted = s_mounted;
    }
    if (!s_mounted) {
        return;
    }

    const char *music_root = SD_MOUNT_POINT "/music";
    DIR *dir = opendir(music_root);
    if (!dir) {
        return;
    }

    if (status) {
        status->music_dir_exists = true;
    }
    if (listing) {
        listing->status.music_dir_exists = true;
    }

    char subdirs[16][64];
    size_t subdir_count = 0;

    struct dirent *entry = NULL;
    while ((entry = readdir(dir)) != NULL) {
        if (entry->d_name[0] == '.') {
            continue;
        }
        if (sd_card_entry_is_dir(music_root, entry)) {
            if (subdir_count < (sizeof(subdirs) / sizeof(subdirs[0])) &&
                strlen(entry->d_name) < sizeof(subdirs[0])) {
                strncpy(subdirs[subdir_count], entry->d_name, sizeof(subdirs[0]) - 1);
                subdirs[subdir_count][sizeof(subdirs[0]) - 1] = '\0';
                subdir_count++;
            }
            continue;
        }
        if (!music_library_is_supported_ext(entry->d_name)) {
            continue;
        }
        if (status && status->music_file_count < UINT16_MAX) {
            status->music_file_count++;
        }
        if (listing) {
            if (listing->status.music_file_count < UINT16_MAX) {
                listing->status.music_file_count++;
            }
            if (listing->listed_file_count < SD_CARD_MUSIC_LIST_MAX_FILES) {
                music_library_utf8_copy(
                    listing->files[listing->listed_file_count],
                    SD_CARD_MUSIC_FILE_NAME_MAX_LEN,
                    entry->d_name
                );
                listing->listed_file_count++;
            }
        }
    }
    closedir(dir);

    for (size_t i = 0; i < subdir_count; i++) {
        char sub_path[160];
        int sn = snprintf(sub_path, sizeof(sub_path), "%s/%s", music_root, subdirs[i]);
        if (sn < 0 || sn >= (int)sizeof(sub_path)) {
            continue;
        }
        DIR *sub = opendir(sub_path);
        if (!sub) {
            continue;
        }
        while ((entry = readdir(sub)) != NULL) {
            if (entry->d_name[0] == '.' || sd_card_entry_is_dir(sub_path, entry)) {
                continue;
            }
            if (!music_library_is_supported_ext(entry->d_name)) {
                continue;
            }
            if (status && status->music_file_count < UINT16_MAX) {
                status->music_file_count++;
            }
            if (listing) {
                if (listing->status.music_file_count < UINT16_MAX) {
                    listing->status.music_file_count++;
                }
                if (listing->listed_file_count < SD_CARD_MUSIC_LIST_MAX_FILES) {
                    char combined[336];
                    int cn = snprintf(combined, sizeof(combined), "%s/%s", subdirs[i], entry->d_name);
                    if (cn > 0) {
                        music_library_utf8_copy(
                            listing->files[listing->listed_file_count],
                            SD_CARD_MUSIC_FILE_NAME_MAX_LEN,
                            combined
                        );
                        listing->listed_file_count++;
                    }
                }
            }
        }
        closedir(sub);
    }
}

esp_err_t sd_card_init(void)
{
    SemaphoreHandle_t mtx = sd_card_mutex();
    if (!mtx) {
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(mtx, portMAX_DELAY);

    if (s_mounted && s_card) {
        xSemaphoreGive(mtx);
        return ESP_OK;
    }

    ESP_LOGI(TAG, "Mounting SD card at %s", SD_MOUNT_POINT);

    esp_vfs_fat_sdmmc_mount_config_t mount_cfg = {
        .format_if_mount_failed = false,
        .max_files = 10,
        .allocation_unit_size = 16 * 1024,
    };

    // TF 的 D3 与 SPI-CS 复用，1-bit 模式下也先强拉高，避免卡误入 SPI/悬空状态。
    gpio_config_t d3_cfg = {
        .pin_bit_mask = BIT64(SDMMC_D3_PIN),
        .mode = GPIO_MODE_OUTPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    ESP_ERROR_CHECK(gpio_config(&d3_cfg));
    gpio_set_level(SDMMC_D3_PIN, 1);

    sdmmc_host_t host = SDMMC_HOST_DEFAULT();

    sdmmc_slot_config_t slot = SDMMC_SLOT_CONFIG_DEFAULT();
    slot.width = 1;
    slot.clk = SDMMC_CLK_PIN;
    slot.cmd = SDMMC_CMD_PIN;
    slot.d0 = SDMMC_DATA_PIN;
    slot.d3 = SDMMC_D3_PIN;

    sdmmc_card_t *card = NULL;
    esp_err_t ret = esp_vfs_fat_sdmmc_mount(SD_MOUNT_POINT, &host, &slot, &mount_cfg, &card);

    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "SD card mount failed: %s", esp_err_to_name(ret));
        gpio_reset_pin(SDMMC_D3_PIN);
        xSemaphoreGive(mtx);
        return ret;
    }

    sdmmc_card_print_info(stdout, card);
    s_card = card;
    __atomic_store_n(&s_mounted, true, __ATOMIC_RELEASE);
    gpio_reset_pin(SDMMC_D3_PIN);
    ESP_LOGI(TAG, "SD card mounted successfully");
    xSemaphoreGive(mtx);
    return ESP_OK;
}

bool sd_card_is_mounted(void)
{
    return __atomic_load_n(&s_mounted, __ATOMIC_ACQUIRE);
}

sdmmc_card_t *sd_card_get_card(void)
{
    SemaphoreHandle_t mtx = sd_card_mutex();
    if (!mtx) {
        return NULL;
    }
    xSemaphoreTake(mtx, portMAX_DELAY);
    sdmmc_card_t *card = s_mounted ? s_card : NULL;
    xSemaphoreGive(mtx);
    return card;
}

esp_err_t sd_card_unmount(void)
{
    SemaphoreHandle_t mtx = sd_card_mutex();
    if (!mtx) {
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(mtx, portMAX_DELAY);
    if (!s_mounted || !s_card) {
        xSemaphoreGive(mtx);
        return ESP_ERR_INVALID_STATE;
    }
    esp_vfs_fat_sdcard_unmount(SD_MOUNT_POINT, s_card);
    __atomic_store_n(&s_mounted, false, __ATOMIC_RELEASE);
    s_card = NULL;
    ESP_LOGI(TAG, "SD card unmounted from VFS");
    xSemaphoreGive(mtx);
    return ESP_OK;
}

esp_err_t sd_card_get_capacity(uint64_t *total_bytes, uint64_t *free_bytes)
{
    if (!total_bytes && !free_bytes) {
        return ESP_ERR_INVALID_ARG;
    }
    SemaphoreHandle_t mtx = sd_card_mutex();
    if (!mtx) {
        return ESP_ERR_NO_MEM;
    }
    xSemaphoreTake(mtx, portMAX_DELAY);
    if (!s_mounted) {
        xSemaphoreGive(mtx);
        return ESP_ERR_INVALID_STATE;
    }
    uint64_t total = 0;
    uint64_t free_b = 0;
    esp_err_t ret = esp_vfs_fat_info(SD_MOUNT_POINT, &total, &free_b);
    xSemaphoreGive(mtx);
    if (ret == ESP_OK) {
        if (total_bytes) {
            *total_bytes = total;
        }
        if (free_bytes) {
            *free_bytes = free_b;
        }
    }
    return ret;
}

void sd_card_get_music_status(sd_card_music_status_t *status)
{
    if (!status) {
        return;
    }
    SemaphoreHandle_t mtx = sd_card_mutex();
    if (!mtx) {
        memset(status, 0, sizeof(*status));
        return;
    }
    xSemaphoreTake(mtx, portMAX_DELAY);
    sd_card_scan_music_locked(status, NULL);
    xSemaphoreGive(mtx);
}

void sd_card_list_music_files(sd_card_music_listing_t *listing)
{
    if (!listing) {
        return;
    }
    SemaphoreHandle_t mtx = sd_card_mutex();
    if (!mtx) {
        memset(listing, 0, sizeof(*listing));
        return;
    }
    xSemaphoreTake(mtx, portMAX_DELAY);
    sd_card_scan_music_locked(NULL, listing);
    xSemaphoreGive(mtx);
}
