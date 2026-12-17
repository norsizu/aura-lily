#include "opus_decode_bridge.h"

#include <limits.h>
#include <stdlib.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "opus.h"

static const char *TAG = "opus_decode_bridge";

struct aura_opus_decoder {
    OpusDecoder *dec;
    SemaphoreHandle_t mutex;
    int sample_rate;
    int channels;
    int pcm_capacity_per_ch;
    int16_t pcm_scratch[];
};

aura_opus_decoder_t *aura_opus_decoder_create(int sample_rate, int channels, int duration_ms)
{
    if (sample_rate <= 0 || channels <= 0 || channels > 2 || duration_ms <= 0) {
        ESP_LOGE(TAG, "Invalid Opus decoder params: sr=%d ch=%d ms=%d",
                 sample_rate, channels, duration_ms);
        return nullptr;
    }

    int capacity_per_ch = (sample_rate / 1000) * duration_ms;
    size_t total_samples = (size_t)capacity_per_ch * (size_t)channels;
    if (capacity_per_ch <= 0 || total_samples > SIZE_MAX / sizeof(int16_t)) {
        return nullptr;
    }

    auto *decoder = static_cast<aura_opus_decoder_t *>(
        calloc(1, sizeof(aura_opus_decoder_t) + total_samples * sizeof(int16_t))
    );
    if (!decoder) {
        ESP_LOGE(TAG, "Failed to allocate Opus decoder bridge struct");
        return nullptr;
    }

    decoder->mutex = xSemaphoreCreateMutex();
    if (!decoder->mutex) {
        ESP_LOGE(TAG, "Failed to create Opus decoder mutex");
        free(decoder);
        return nullptr;
    }

    int error = OPUS_OK;
    decoder->dec = opus_decoder_create(sample_rate, channels, &error);
    if (!decoder->dec || error != OPUS_OK) {
        ESP_LOGE(TAG, "Failed to create audio decoder, error code: %d", error);
        if (decoder->dec) {
            opus_decoder_destroy(decoder->dec);
        }
        vSemaphoreDelete(decoder->mutex);
        free(decoder);
        return nullptr;
    }

    decoder->sample_rate = sample_rate;
    decoder->channels = channels;
    decoder->pcm_capacity_per_ch = capacity_per_ch;
    return decoder;
}

void aura_opus_decoder_destroy(aura_opus_decoder_t *decoder)
{
    if (!decoder) return;
    if (decoder->mutex) {
        xSemaphoreTake(decoder->mutex, portMAX_DELAY);
    }
    if (decoder->dec) {
        opus_decoder_destroy(decoder->dec);
        decoder->dec = nullptr;
    }
    if (decoder->mutex) {
        xSemaphoreGive(decoder->mutex);
        vSemaphoreDelete(decoder->mutex);
        decoder->mutex = nullptr;
    }
    free(decoder);
}

void aura_opus_decoder_reset(aura_opus_decoder_t *decoder)
{
    if (!decoder || !decoder->dec) return;
    if (decoder->mutex && xSemaphoreTake(decoder->mutex, portMAX_DELAY) != pdTRUE) {
        return;
    }
    if (decoder->dec) {
        opus_decoder_ctl(decoder->dec, OPUS_RESET_STATE);
    }
    if (decoder->mutex) {
        xSemaphoreGive(decoder->mutex);
    }
}

bool aura_opus_decoder_decode(
    aura_opus_decoder_t *decoder,
    const uint8_t *opus,
    size_t opus_len,
    const int16_t **pcm_out,
    size_t *pcm_samples
)
{
    if (!decoder || !decoder->dec || !opus || opus_len == 0 || !pcm_out || !pcm_samples) {
        return false;
    }
    if (opus_len > (size_t)INT32_MAX) {
        return false;
    }

    if (decoder->mutex && xSemaphoreTake(decoder->mutex, portMAX_DELAY) != pdTRUE) {
        return false;
    }

    int decoded_per_ch = opus_decode(
        decoder->dec,
        opus,
        (opus_int32)opus_len,
        decoder->pcm_scratch,
        decoder->pcm_capacity_per_ch,
        0
    );

    if (decoder->mutex) {
        xSemaphoreGive(decoder->mutex);
    }

    if (decoded_per_ch < 0) {
        ESP_LOGE(TAG, "Failed to decode audio, error code: %d", decoded_per_ch);
        return false;
    }

    *pcm_out = decoded_per_ch > 0 ? decoder->pcm_scratch : nullptr;
    *pcm_samples = (size_t)decoded_per_ch * (size_t)decoder->channels;
    return true;
}
