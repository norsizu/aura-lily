#include "music_library.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#include "esp_heap_caps.h"
#include "esp_log.h"

static const char *TAG = "music_library";

static void *psram_calloc(size_t nmemb, size_t size)
{
    void *ptr = heap_caps_calloc(nmemb, size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!ptr) {
        ptr = calloc(nmemb, size);
    }
    return ptr;
}

static uint16_t read_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t read_le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) |
           ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) |
           (uint32_t)p[3];
}

static uint64_t read_be64(const uint8_t *p)
{
    return ((uint64_t)read_be32(p) << 32) | (uint64_t)read_be32(p + 4);
}

void music_library_utf8_copy(char *dst, size_t dst_size, const char *src)
{
    if (!dst || dst_size == 0) {
        return;
    }
    dst[0] = '\0';
    if (!src) {
        return;
    }

    size_t max_copy = dst_size - 1;
    size_t len = strlen(src);
    if (len <= max_copy) {
        memcpy(dst, src, len + 1);
        return;
    }

    /* Walk back across any truncated UTF-8 continuation bytes (10xxxxxx). */
    size_t cut = max_copy;
    while (cut > 0 && (((uint8_t)src[cut] & 0xC0) == 0x80)) {
        cut--;
    }
    /* If cut stopped at a multi-byte lead byte whose sequence won't fit, drop it. */
    if (cut > 0) {
        uint8_t lead = (uint8_t)src[cut];
        size_t expected = 1;
        if ((lead & 0xE0) == 0xC0) expected = 2;
        else if ((lead & 0xF0) == 0xE0) expected = 3;
        else if ((lead & 0xF8) == 0xF0) expected = 4;
        if (expected > 1 && cut + expected > max_copy) {
            /* Leave cut right before that incomplete character. */
        } else if (cut < max_copy && expected == 1 && (lead & 0x80) == 0) {
            cut = max_copy;
        }
    }
    memcpy(dst, src, cut);
    dst[cut] = '\0';
}

bool music_library_utf8_contains_icase(const char *haystack, const char *needle)
{
    if (!needle || needle[0] == '\0') {
        return true;
    }
    if (!haystack || haystack[0] == '\0') {
        return false;
    }

    size_t needle_len = strlen(needle);
    for (const char *p = haystack; *p != '\0'; p++) {
        size_t i = 0;
        while (i < needle_len && p[i] != '\0') {
            unsigned char hc = (unsigned char)p[i];
            unsigned char nc = (unsigned char)needle[i];
            if (hc < 0x80 && nc < 0x80) {
                if (tolower(hc) != tolower(nc)) {
                    break;
                }
            } else if (hc != nc) {
                break;
            }
            i++;
        }
        if (i == needle_len) {
            return true;
        }
    }
    return false;
}

music_format_t music_library_format_from_name(const char *name)
{
    if (!name || name[0] == '\0' || name[0] == '.') {
        return MUSIC_FORMAT_UNKNOWN;
    }
    const char *ext = strrchr(name, '.');
    if (!ext) {
        return MUSIC_FORMAT_UNKNOWN;
    }
    if (strcasecmp(ext, ".mp3") == 0) return MUSIC_FORMAT_MP3;
    if (strcasecmp(ext, ".wav") == 0) return MUSIC_FORMAT_WAV;
    if (strcasecmp(ext, ".m4a") == 0) return MUSIC_FORMAT_M4A;
    if (strcasecmp(ext, ".aac") == 0) return MUSIC_FORMAT_AAC;
    return MUSIC_FORMAT_UNKNOWN;
}

bool music_library_is_supported_ext(const char *name)
{
    return music_library_format_from_name(name) != MUSIC_FORMAT_UNKNOWN;
}

static bool entry_is_dir(const char *parent_path, const struct dirent *entry)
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
    char full_path[MUSIC_LIBRARY_PATH_MAX];
    int n = snprintf(full_path, sizeof(full_path), "%s/%s", parent_path, entry->d_name);
    if (n < 0 || n >= (int)sizeof(full_path)) {
        return false;
    }
    struct stat st = {0};
    return (stat(full_path, &st) == 0) && S_ISDIR(st.st_mode);
}

static uint32_t parse_wav_duration_ms(FILE *f, uint32_t file_size)
{
    if (file_size < 44) {
        return 0;
    }
    if (fseek(f, 12, SEEK_SET) != 0) {
        return 0;
    }

    uint32_t byte_rate = 0;
    uint32_t data_size = 0;
    for (int chunk = 0; chunk < 16; chunk++) {
        uint8_t hdr[8];
        if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr)) {
            break;
        }
        uint32_t chunk_size = read_le32(hdr + 4);
        if (memcmp(hdr, "fmt ", 4) == 0 && chunk_size >= 16) {
            uint8_t fmt[16];
            if (fread(fmt, 1, sizeof(fmt), f) != sizeof(fmt)) {
                break;
            }
            byte_rate = read_le32(fmt + 8);
            uint32_t rem = chunk_size - sizeof(fmt) + (chunk_size & 1U);
            if (rem > 0 && fseek(f, (long)rem, SEEK_CUR) != 0) {
                break;
            }
        } else if (memcmp(hdr, "data", 4) == 0) {
            data_size = chunk_size;
            break;
        } else {
            uint32_t skip = chunk_size + (chunk_size & 1U);
            if (skip == 0 || fseek(f, (long)skip, SEEK_CUR) != 0) {
                break;
            }
        }
        if (byte_rate > 0 && data_size > 0) {
            break;
        }
    }

    if (byte_rate == 0 || data_size == 0) {
        return 0;
    }
    return (uint32_t)(((uint64_t)data_size * 1000ULL) / (uint64_t)byte_rate);
}

static uint32_t parse_m4a_mvhd_duration_ms(FILE *f, uint64_t moov_end)
{
    for (int i = 0; i < 32; i++) {
        long pos = ftell(f);
        if (pos < 0 || (uint64_t)pos + 8 > moov_end) {
            break;
        }
        uint8_t hdr[8];
        if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr)) {
            break;
        }
        uint64_t box_size = read_be32(hdr);
        uint64_t hdr_size = 8;
        if (box_size == 1) {
            uint8_t ext[8];
            if (fread(ext, 1, sizeof(ext), f) != sizeof(ext)) {
                break;
            }
            box_size = read_be64(ext);
            hdr_size = 16;
        } else if (box_size == 0) {
            box_size = moov_end - (uint64_t)pos;
        }
        if (box_size < hdr_size) {
            break;
        }

        if (memcmp(hdr + 4, "mvhd", 4) == 0) {
            uint8_t ver[4];
            if (fread(ver, 1, sizeof(ver), f) != sizeof(ver)) {
                return 0;
            }
            if (ver[0] == 0) {
                uint8_t body[16];
                if (fread(body, 1, sizeof(body), f) != sizeof(body)) {
                    return 0;
                }
                uint32_t timescale = read_be32(body + 8);
                uint32_t duration = read_be32(body + 12);
                if (timescale == 0) return 0;
                return (uint32_t)(((uint64_t)duration * 1000ULL) / (uint64_t)timescale);
            } else if (ver[0] == 1) {
                uint8_t body[28];
                if (fread(body, 1, sizeof(body), f) != sizeof(body)) {
                    return 0;
                }
                uint32_t timescale = read_be32(body + 16);
                uint64_t duration = read_be64(body + 20);
                if (timescale == 0) return 0;
                return (uint32_t)((duration * 1000ULL) / (uint64_t)timescale);
            }
            return 0;
        }

        uint64_t next_pos = (uint64_t)pos + box_size;
        if (next_pos > moov_end || fseek(f, (long)next_pos, SEEK_SET) != 0) {
            break;
        }
    }
    return 0;
}

static uint32_t parse_m4a_duration_ms(FILE *f, uint32_t file_size)
{
    if (fseek(f, 0, SEEK_SET) != 0) {
        return 0;
    }

    for (int i = 0; i < 32; i++) {
        long pos = ftell(f);
        if (pos < 0 || (uint64_t)pos + 8 > file_size) {
            break;
        }
        uint8_t hdr[8];
        if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr)) {
            break;
        }
        uint64_t box_size = read_be32(hdr);
        uint64_t hdr_size = 8;
        if (box_size == 1) {
            uint8_t ext[8];
            if (fread(ext, 1, sizeof(ext), f) != sizeof(ext)) {
                break;
            }
            box_size = read_be64(ext);
            hdr_size = 16;
        } else if (box_size == 0) {
            box_size = (uint64_t)file_size - (uint64_t)pos;
        }
        if (box_size < hdr_size) {
            break;
        }

        if (memcmp(hdr + 4, "moov", 4) == 0) {
            uint64_t moov_end = (uint64_t)pos + box_size;
            if (moov_end > file_size) {
                moov_end = file_size;
            }
            return parse_m4a_mvhd_duration_ms(f, moov_end);
        }

        uint64_t next_pos = (uint64_t)pos + box_size;
        if (next_pos > file_size || fseek(f, (long)next_pos, SEEK_SET) != 0) {
            break;
        }
    }
    return 0;
}

static uint32_t parse_mp3_duration_ms(FILE *f, uint32_t file_size, const uint8_t *head)
{
    uint32_t offset = 0;
    if (memcmp(head, "ID3", 3) == 0) {
        uint32_t tag_size = ((uint32_t)(head[6] & 0x7F) << 21) |
                            ((uint32_t)(head[7] & 0x7F) << 14) |
                            ((uint32_t)(head[8] & 0x7F) << 7) |
                            (uint32_t)(head[9] & 0x7F);
        offset = 10 + tag_size;
        if (head[5] & 0x10) {
            offset += 10; /* ID3v2 footer */
        }
    }
    if (offset >= file_size) {
        return 0;
    }

    uint8_t buf[512];
    if (fseek(f, (long)offset, SEEK_SET) != 0) {
        return 0;
    }
    size_t n = fread(buf, 1, sizeof(buf), f);
    if (n < 4) {
        return 0;
    }

    static const uint16_t br_v1_l3[16] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0};
    static const uint16_t br_v2_l3[16] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0};
    static const uint16_t sr_v1[3] = {44100, 48000, 32000};

    for (size_t i = 0; i + 4 <= n; i++) {
        if (buf[i] != 0xFF || (buf[i + 1] & 0xE0) != 0xE0) {
            continue;
        }
        uint8_t ver_id = (buf[i + 1] >> 3) & 0x03; /* 0=2.5, 1=res, 2=2, 3=1 */
        uint8_t layer = (buf[i + 1] >> 1) & 0x03;  /* 1=III, 2=II, 3=I */
        uint8_t br_idx = (buf[i + 2] >> 4) & 0x0F;
        uint8_t sr_idx = (buf[i + 2] >> 2) & 0x03;
        uint8_t ch_mode = (buf[i + 3] >> 6) & 0x03;
        if (ver_id == 1 || layer == 0 || br_idx == 0 || br_idx == 15 || sr_idx == 3) {
            continue;
        }

        uint32_t sr = sr_v1[sr_idx];
        if (ver_id == 2) sr /= 2;
        else if (ver_id == 0) sr /= 4;

        uint32_t samples_per_frame = (layer == 3) ? 384 : ((ver_id == 3 || layer == 2) ? 1152 : 576);

        uint32_t xing_off = i + 4 + ((ver_id == 3) ? ((ch_mode == 3) ? 17 : 32) : ((ch_mode == 3) ? 9 : 17));
        if (xing_off + 12 <= n &&
            (memcmp(buf + xing_off, "Xing", 4) == 0 || memcmp(buf + xing_off, "Info", 4) == 0)) {
            uint32_t flags = read_be32(buf + xing_off + 4);
            if ((flags & 0x01U) && sr > 0) {
                uint32_t frames = read_be32(buf + xing_off + 8);
                if (frames > 0) {
                    return (uint32_t)(((uint64_t)frames * samples_per_frame * 1000ULL) / sr);
                }
            }
        }
        uint32_t vbri_off = i + 4 + 32;
        if (vbri_off + 18 <= n && memcmp(buf + vbri_off, "VBRI", 4) == 0 && sr > 0) {
            uint32_t frames = read_be32(buf + vbri_off + 14);
            if (frames > 0) {
                return (uint32_t)(((uint64_t)frames * samples_per_frame * 1000ULL) / sr);
            }
        }

        uint32_t kbps = (ver_id == 3) ? br_v1_l3[br_idx] : br_v2_l3[br_idx];
        if (layer != 1) {
            /* Layer I/II CBR fallback: rough 128kbps if non-L3 */
            kbps = (kbps > 0) ? kbps : 128;
        }
        if (kbps > 0) {
            uint32_t frame_start = offset + (uint32_t)i;
            uint32_t audio_bytes = (file_size > frame_start) ? (file_size - frame_start) : 0;
            return (uint32_t)(((uint64_t)audio_bytes * 8ULL) / (uint64_t)kbps);
        }
        break;
    }
    return 0;
}

static uint32_t parse_aac_duration_ms(FILE *f, uint32_t file_size, const uint8_t *head)
{
    static const uint32_t aac_sr[13] = {
        96000, 88200, 64000, 48000, 44100, 32000,
        24000, 22050, 16000, 12000, 11025, 8000, 7350
    };

    uint32_t pos = 0;
    if (memcmp(head, "ID3", 3) == 0) {
        uint32_t tag_size = ((uint32_t)(head[6] & 0x7F) << 21) |
                            ((uint32_t)(head[7] & 0x7F) << 14) |
                            ((uint32_t)(head[8] & 0x7F) << 7) |
                            (uint32_t)(head[9] & 0x7F);
        pos = 10 + tag_size;
    }

    uint32_t total_frame_bytes = 0;
    uint32_t frames = 0;
    uint32_t sample_rate = 0;
    uint32_t audio_start = pos;

    for (int iter = 0; iter < 16 && pos + 7 <= file_size; iter++) {
        uint8_t adts[7];
        if (fseek(f, (long)pos, SEEK_SET) != 0 || fread(adts, 1, sizeof(adts), f) != sizeof(adts)) {
            break;
        }
        if (adts[0] != 0xFF || (adts[1] & 0xF6) != 0xF0) {
            break;
        }
        uint8_t sr_idx = (adts[2] >> 2) & 0x0F;
        if (sr_idx >= 13) {
            break;
        }
        uint32_t frame_len = ((uint32_t)(adts[3] & 0x03) << 11) |
                             ((uint32_t)adts[4] << 3) |
                             ((uint32_t)(adts[5] >> 5) & 0x07);
        if (frame_len < 7 || pos + frame_len > file_size) {
            break;
        }
        if (sample_rate == 0) {
            sample_rate = aac_sr[sr_idx];
        }
        total_frame_bytes += frame_len;
        frames++;
        pos += frame_len;
    }

    if (frames == 0 || sample_rate == 0 || total_frame_bytes == 0 || file_size <= audio_start) {
        return 0;
    }
    uint32_t audio_bytes = file_size - audio_start;
    uint64_t avg_frame = total_frame_bytes;
    return (uint32_t)(((uint64_t)audio_bytes * (uint64_t)frames * 1024ULL * 1000ULL) /
                      (avg_frame * (uint64_t)sample_rate));
}

/*
 * Reject directory entries that carry an audio extension but are not audio
 * (e.g. macOS AppleDouble sidecars "._name.mp3" or 8.3 aliases), and compute
 * container duration where available.
 */
static bool inspect_audio_file(const char *path,
                               music_format_t format,
                               uint32_t *out_file_size,
                               uint32_t *out_duration_ms)
{
    if (out_file_size) *out_file_size = 0;
    if (out_duration_ms) *out_duration_ms = 0;

    struct stat st = {0};
    if (stat(path, &st) != 0 || st.st_size < 16) {
        ESP_LOGW(TAG, "Skipping unreadable/tiny track: %s", path);
        return false;
    }

    FILE *file = fopen(path, "rb");
    if (!file) {
        ESP_LOGW(TAG, "Skipping unreadable track: %s", path);
        return false;
    }

    unsigned char head[12] = {0};
    size_t read = fread(head, 1, sizeof(head), file);
    if (read < sizeof(head)) {
        fclose(file);
        ESP_LOGW(TAG, "Skipping tiny non-audio file: %s", path);
        return false;
    }

    static const unsigned char apple_double_magic[4] = {0x00, 0x05, 0x16, 0x07};
    if (memcmp(head, apple_double_magic, sizeof(apple_double_magic)) == 0) {
        fclose(file);
        ESP_LOGW(TAG, "Skipping AppleDouble metadata file: %s", path);
        return false;
    }

    if (format == MUSIC_FORMAT_WAV &&
        (memcmp(head, "RIFF", 4) != 0 || memcmp(head + 8, "WAVE", 4) != 0)) {
        fclose(file);
        ESP_LOGW(TAG, "Skipping .wav without RIFF/WAVE header: %s", path);
        return false;
    }

    uint32_t fsize = (uint32_t)st.st_size;
    if (out_file_size) {
        *out_file_size = fsize;
    }

    if (out_duration_ms) {
        uint32_t dur = 0;
        switch (format) {
            case MUSIC_FORMAT_WAV:
                dur = parse_wav_duration_ms(file, fsize);
                break;
            case MUSIC_FORMAT_M4A:
                dur = parse_m4a_duration_ms(file, fsize);
                break;
            case MUSIC_FORMAT_MP3:
                dur = parse_mp3_duration_ms(file, fsize, head);
                break;
            case MUSIC_FORMAT_AAC:
                dur = parse_aac_duration_ms(file, fsize, head);
                break;
            default:
                break;
        }
        *out_duration_ms = dur;
    }

    fclose(file);
    return true;
}

static void extract_title_without_ext(char *dst, size_t dst_size, const char *filename)
{
    if (!dst || dst_size == 0) {
        return;
    }
    dst[0] = '\0';
    if (!filename) {
        return;
    }
    const char *dot = strrchr(filename, '.');
    size_t stem_len = dot ? (size_t)(dot - filename) : strlen(filename);
    if (stem_len == 0) {
        music_library_utf8_copy(dst, dst_size, filename);
        return;
    }
    char temp[MUSIC_LIBRARY_PATH_MAX];
    size_t copy_len = stem_len < (sizeof(temp) - 1) ? stem_len : (sizeof(temp) - 1);
    memcpy(temp, filename, copy_len);
    temp[copy_len] = '\0';
    music_library_utf8_copy(dst, dst_size, temp);
}

static int compare_folders(const void *lhs, const void *rhs)
{
    return strcasecmp((const char *)lhs, (const char *)rhs);
}

static int compare_tracks(const void *lhs, const void *rhs)
{
    const music_track_t *a = (const music_track_t *)lhs;
    const music_track_t *b = (const music_track_t *)rhs;
    int fc = strcasecmp(a->folder, b->folder);
    if (fc != 0) {
        return fc;
    }
    int tc = strcasecmp(a->title, b->title);
    if (tc != 0) {
        return tc;
    }
    return strcasecmp(a->path, b->path);
}

static void scan_directory_level(music_library_t *lib,
                                 const char *dir_path,
                                 const char *folder_name,
                                 bool *out_had_tracks)
{
    if (out_had_tracks) {
        *out_had_tracks = false;
    }
    DIR *dir = opendir(dir_path);
    if (!dir) {
        return;
    }

    struct dirent *entry = NULL;
    while ((entry = readdir(dir)) != NULL && lib->count < lib->capacity) {
        if (entry->d_name[0] == '.' || entry_is_dir(dir_path, entry)) {
            continue;
        }
        music_format_t fmt = music_library_format_from_name(entry->d_name);
        if (fmt == MUSIC_FORMAT_UNKNOWN) {
            continue;
        }

        music_track_t *track = &lib->tracks[lib->count];
        memset(track, 0, sizeof(*track));
        int written = snprintf(track->path, sizeof(track->path), "%s/%s", dir_path, entry->d_name);
        if (written < 0 || written >= (int)sizeof(track->path)) {
            ESP_LOGW(TAG, "Skipping long music path: %s", entry->d_name);
            continue;
        }
        if (!inspect_audio_file(track->path, fmt, &track->file_size, &track->duration_ms)) {
            continue;
        }
        extract_title_without_ext(track->title, sizeof(track->title), entry->d_name);
        music_library_utf8_copy(track->folder, sizeof(track->folder), folder_name ? folder_name : "");
        track->format = fmt;
        lib->count++;
        if (out_had_tracks) {
            *out_had_tracks = true;
        }
    }
    closedir(dir);
}

esp_err_t music_library_init(music_library_t *lib, size_t max_tracks, size_t max_folders)
{
    if (!lib || max_tracks == 0 || max_folders == 0) {
        return ESP_ERR_INVALID_ARG;
    }
    memset(lib, 0, sizeof(*lib));
    lib->tracks = (music_track_t *)psram_calloc(max_tracks, sizeof(music_track_t));
    lib->folders = (char (*)[MUSIC_LIBRARY_FOLDER_MAX])psram_calloc(max_folders, MUSIC_LIBRARY_FOLDER_MAX);
    if (!lib->tracks || !lib->folders) {
        music_library_deinit(lib);
        return ESP_ERR_NO_MEM;
    }
    lib->capacity = max_tracks;
    lib->folder_capacity = max_folders;
    return ESP_OK;
}

void music_library_deinit(music_library_t *lib)
{
    if (!lib) {
        return;
    }
    free(lib->tracks);
    free(lib->folders);
    memset(lib, 0, sizeof(*lib));
}

esp_err_t music_library_scan(music_library_t *lib, const char *root_dir, bool scan_subfolders)
{
    if (!lib || !lib->tracks || !lib->folders || !root_dir || root_dir[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }

    lib->count = 0;
    lib->folder_count = 0;

    DIR *dir = opendir(root_dir);
    if (!dir) {
        ESP_LOGW(TAG, "Music directory missing: %s", root_dir);
        return ESP_ERR_NOT_FOUND;
    }

    char (*candidate_folders)[MUSIC_LIBRARY_FOLDER_MAX] = NULL;
    size_t candidate_count = 0;
    if (scan_subfolders) {
        candidate_folders = (char (*)[MUSIC_LIBRARY_FOLDER_MAX])psram_calloc(
            lib->folder_capacity, MUSIC_LIBRARY_FOLDER_MAX);
    }

    struct dirent *entry = NULL;
    while ((entry = readdir(dir)) != NULL) {
        if (entry->d_name[0] == '.') {
            continue;
        }
        if (entry_is_dir(root_dir, entry)) {
            if (scan_subfolders && candidate_folders && candidate_count < lib->folder_capacity) {
                music_library_utf8_copy(candidate_folders[candidate_count],
                                        MUSIC_LIBRARY_FOLDER_MAX,
                                        entry->d_name);
                if (candidate_folders[candidate_count][0] != '\0') {
                    candidate_count++;
                }
            }
            continue;
        }
        if (lib->count >= lib->capacity) {
            continue;
        }
        music_format_t fmt = music_library_format_from_name(entry->d_name);
        if (fmt == MUSIC_FORMAT_UNKNOWN) {
            continue;
        }
        music_track_t *track = &lib->tracks[lib->count];
        memset(track, 0, sizeof(*track));
        int written = snprintf(track->path, sizeof(track->path), "%s/%s", root_dir, entry->d_name);
        if (written < 0 || written >= (int)sizeof(track->path)) {
            ESP_LOGW(TAG, "Skipping long music path: %s", entry->d_name);
            continue;
        }
        if (!inspect_audio_file(track->path, fmt, &track->file_size, &track->duration_ms)) {
            continue;
        }
        extract_title_without_ext(track->title, sizeof(track->title), entry->d_name);
        track->folder[0] = '\0';
        track->format = fmt;
        lib->count++;
    }
    closedir(dir);

    if (candidate_folders) {
        if (candidate_count > 1) {
            qsort(candidate_folders, candidate_count, MUSIC_LIBRARY_FOLDER_MAX, compare_folders);
        }
        for (size_t i = 0; i < candidate_count && lib->count < lib->capacity; i++) {
            char sub_path[MUSIC_LIBRARY_PATH_MAX];
            int n = snprintf(sub_path, sizeof(sub_path), "%s/%s", root_dir, candidate_folders[i]);
            if (n < 0 || n >= (int)sizeof(sub_path)) {
                continue;
            }
            bool had_tracks = false;
            scan_directory_level(lib, sub_path, candidate_folders[i], &had_tracks);
            if (had_tracks && lib->folder_count < lib->folder_capacity) {
                music_library_utf8_copy(lib->folders[lib->folder_count],
                                        MUSIC_LIBRARY_FOLDER_MAX,
                                        candidate_folders[i]);
                lib->folder_count++;
            }
        }
        free(candidate_folders);
    }

    if (lib->count > 1) {
        qsort(lib->tracks, lib->count, sizeof(music_track_t), compare_tracks);
    }

    if (lib->count == 0) {
        ESP_LOGW(TAG, "No playable files found under %s", root_dir);
        return ESP_ERR_NOT_FOUND;
    }

    ESP_LOGI(TAG, "Scanned %u tracks across %u subfolders under %s",
             (unsigned)lib->count, (unsigned)lib->folder_count, root_dir);
    size_t log_n = lib->count < 16 ? lib->count : 16;
    for (size_t i = 0; i < log_n; i++) {
        ESP_LOGI(TAG, "  [%u] title='%s' (len=%u)",
                 (unsigned)(i + 1), lib->tracks[i].title,
                 (unsigned)strlen(lib->tracks[i].title));
    }
    return ESP_OK;
}

bool music_library_has_supported_files(const char *root_dir)
{
    if (!root_dir || root_dir[0] == '\0') {
        return false;
    }

    DIR *dir = opendir(root_dir);
    if (!dir) {
        return false;
    }

    char subdirs[16][MUSIC_LIBRARY_FOLDER_MAX];
    size_t subdir_count = 0;
    bool found = false;

    struct dirent *entry = NULL;
    while ((entry = readdir(dir)) != NULL) {
        if (entry->d_name[0] == '.') {
            continue;
        }
        if (entry_is_dir(root_dir, entry)) {
            if (subdir_count < (sizeof(subdirs) / sizeof(subdirs[0]))) {
                music_library_utf8_copy(subdirs[subdir_count], MUSIC_LIBRARY_FOLDER_MAX, entry->d_name);
                subdir_count++;
            }
            continue;
        }
        music_format_t fmt = music_library_format_from_name(entry->d_name);
        if (fmt == MUSIC_FORMAT_UNKNOWN) {
            continue;
        }
        char full_path[MUSIC_LIBRARY_PATH_MAX];
        int n = snprintf(full_path, sizeof(full_path), "%s/%s", root_dir, entry->d_name);
        if (n > 0 && n < (int)sizeof(full_path) && inspect_audio_file(full_path, fmt, NULL, NULL)) {
            found = true;
            break;
        }
    }
    closedir(dir);

    for (size_t i = 0; !found && i < subdir_count; i++) {
        char sub_path[MUSIC_LIBRARY_PATH_MAX];
        int n = snprintf(sub_path, sizeof(sub_path), "%s/%s", root_dir, subdirs[i]);
        if (n < 0 || n >= (int)sizeof(sub_path)) {
            continue;
        }
        DIR *sub = opendir(sub_path);
        if (!sub) {
            continue;
        }
        while ((entry = readdir(sub)) != NULL) {
            if (entry->d_name[0] == '.' || entry_is_dir(sub_path, entry)) {
                continue;
            }
            music_format_t fmt = music_library_format_from_name(entry->d_name);
            if (fmt == MUSIC_FORMAT_UNKNOWN) {
                continue;
            }
            char full_path[MUSIC_LIBRARY_PATH_MAX];
            int fn = snprintf(full_path, sizeof(full_path), "%s/%s", sub_path, entry->d_name);
            if (fn > 0 && fn < (int)sizeof(full_path) && inspect_audio_file(full_path, fmt, NULL, NULL)) {
                found = true;
                break;
            }
        }
        closedir(sub);
    }

    return found;
}
