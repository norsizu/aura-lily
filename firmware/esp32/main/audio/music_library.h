#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MUSIC_LIBRARY_MAX_TRACKS   512
#define MUSIC_LIBRARY_MAX_FOLDERS  64
#define MUSIC_LIBRARY_PATH_MAX     256
#define MUSIC_LIBRARY_TITLE_MAX    160
#define MUSIC_LIBRARY_FOLDER_MAX   64

typedef enum {
    MUSIC_FORMAT_UNKNOWN = 0,
    MUSIC_FORMAT_MP3,
    MUSIC_FORMAT_WAV,
    MUSIC_FORMAT_M4A,
    MUSIC_FORMAT_AAC,
} music_format_t;

typedef struct {
    char path[MUSIC_LIBRARY_PATH_MAX];
    char title[MUSIC_LIBRARY_TITLE_MAX];
    char folder[MUSIC_LIBRARY_FOLDER_MAX];
    uint32_t duration_ms;
    uint32_t file_size;
    music_format_t format;
} music_track_t;

typedef struct {
    music_track_t *tracks;
    size_t count;
    size_t capacity;
    char (*folders)[MUSIC_LIBRARY_FOLDER_MAX];
    size_t folder_count;
    size_t folder_capacity;
} music_library_t;

bool music_library_has_supported_files(const char *root_dir);
bool music_library_is_supported_ext(const char *name);
music_format_t music_library_format_from_name(const char *name);

esp_err_t music_library_init(music_library_t *lib, size_t max_tracks, size_t max_folders);
void music_library_deinit(music_library_t *lib);
esp_err_t music_library_scan(music_library_t *lib, const char *root_dir, bool scan_subfolders);

void music_library_utf8_copy(char *dst, size_t dst_size, const char *src);
bool music_library_utf8_contains_icase(const char *haystack, const char *needle);

#ifdef __cplusplus
}
#endif
