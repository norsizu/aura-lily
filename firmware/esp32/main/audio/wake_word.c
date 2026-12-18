#include "wake_word.h"
#include "esp_log.h"
#include "esp_mn_iface.h"
#include "esp_mn_models.h"
#include "esp_mn_speech_commands.h"
#include "esp_process_sdkconfig.h"
#include "model_path.h"
#include "esp_heap_caps.h"
#include "esp_timer.h"
#include <math.h>
#include <string.h>

static const char *TAG = "wake_word";

static esp_mn_iface_t *s_multinet = NULL;
static model_iface_data_t *s_model_data = NULL;
static volatile bool s_detected = false;
static volatile bool s_running = false;

#define WAKE_WORD_COMMAND_ID 1
#define WAKE_WORD_COMMAND_TEXT "ni hao ao la"      /* 你好Aura（主发音） */
#define WAKE_WORD_COMMAND_TEXT_ALT "ni hao ou la"  /* 你好Aura（欧拉变体发音） */
#define WAKE_WORD_DECOY_COMMAND_ID_BASE 100
/* 唤醒阈值改为可调 (默认 0.40 中灵敏度，支持 0.20 高 / 0.40 中 / 0.60 一般)。 */
#define WAKE_WORD_DEFAULT_THRESHOLD 0.40f
#define WAKE_WORD_MIN_THRESHOLD     0.10f
#define WAKE_WORD_MAX_THRESHOLD     0.90f
#define WAKE_WORD_HIGH_CONF_PROB    0.90f
#define WAKE_WORD_STRONG_PEAK_PROB  0.85f

static volatile float s_target_threshold = WAKE_WORD_DEFAULT_THRESHOLD;
static float s_applied_threshold = -1.0f;
static int s_noise_floor_rms = 0;

/*
 * MultiNet is a command recognizer, not a dedicated always-on wake-word model.
 * Running it with only one command in IDLE can force-match nearby loud speech
 * to "dou dou". Keep guarded model thresholds, add negative classes, then pass
 * every "dou dou" candidate through this acoustic shape gate.
 */
/* RMS=18 时办公室底噪也被算成"语音"，导致安静计时攒不够、语音段无限延长，
 * 正常音量总被 no_pre_quiet / continuous_speech 拒掉，只剩喊叫可用。
 * 提高语音判定线让底噪归为安静；同时把强命中免检的峰值要求降到正常
 * 说话音量可达的水平，并放宽说话前的安静时长。 */
#define WAKE_WORD_VOICE_RMS_THRESHOLD       40
#define WAKE_WORD_MIN_PEAK_RMS              20
#define WAKE_WORD_STRONG_PEAK_RMS           800
#define WAKE_WORD_MIN_VOICE_RUN_MS          320
#define WAKE_WORD_HIGH_CONF_MIN_VOICE_MS    96
#define WAKE_WORD_MAX_VOICE_RUN_MS          1450
#define WAKE_WORD_MIN_PRE_QUIET_MS          80
#define WAKE_WORD_SPEECH_GAP_RESET_MS       220
#define WAKE_WORD_ACCEPT_COOLDOWN_MS        2500

static const char *const s_decoy_commands[] = {
    "da kai kong tiao",
    "guan bi kong tiao",
    "zeng da feng su",
    "jian xiao feng su",
    "kai shi bo fang",
    "zan ting bo fang",
    "da kai dian deng",
    "guan bi dian deng",
    "ni hao xiao zhi",
    "xiao ai tong xue",
    "xiao du xiao du",
    "xiao yi xiao yi",
    "tian mao jing ling",
    "hai le xin",
};

/* ── 环形缓冲区: 存最近 ~2 秒的 PCM (16kHz mono) ── */
#define RING_BUF_SECONDS    2
#define RING_BUF_SAMPLES    (16000 * RING_BUF_SECONDS)  /* 32000 samples = 64KB */
static int16_t *s_ring_buf = NULL;
static int s_ring_write_pos = 0;     /* 下一个写入位置 */
static int s_ring_total_written = 0; /* 总共写入的样本数 (用于判断 buffer 是否已满) */
static int s_ring_detect_pos = 0;    /* 检测到唤醒词时的写入位置 */
static int64_t s_last_accept_ms = 0;
static int s_voice_run_ms = 0;
static int s_voice_gap_ms = 0;
static int s_quiet_run_ms = 0;
static int s_pre_voice_quiet_ms = 0;
static int s_voice_peak_rms = 0;
/* MultiNet 报告通常晚于词尾音频，保留刚结束的语音段供门控回看。 */
#define WAKE_WORD_SEGMENT_HOLD_MS 1200
static int s_prev_voice_peak_rms = 0;
static int s_prev_voice_run_ms = 0;
static int s_prev_pre_voice_quiet_ms = 0;
static int64_t s_prev_voice_end_ms = 0;

static int wake_word_pcm_rms(const int16_t *pcm, int samples)
{
    if (!pcm || samples <= 0) {
        return 0;
    }
    int64_t energy = 0;
    for (int i = 0; i < samples; i++) {
        energy += (int64_t)pcm[i] * pcm[i];
    }
    return (int)sqrt((double)energy / samples);
}

static void wake_word_reset_gate_state(void)
{
    s_voice_run_ms = 0;
    s_voice_gap_ms = 0;
    s_quiet_run_ms = 0;
    s_pre_voice_quiet_ms = 0;
    s_voice_peak_rms = 0;
    s_prev_voice_peak_rms = 0;
    s_prev_voice_run_ms = 0;
    s_prev_pre_voice_quiet_ms = 0;
    s_prev_voice_end_ms = 0;
}

static void wake_word_update_gate_state(int rms, int chunk_ms)
{
    if (chunk_ms <= 0) {
        chunk_ms = 1;
    }

    if (rms >= WAKE_WORD_VOICE_RMS_THRESHOLD) {
        if (s_voice_run_ms == 0) {
            s_pre_voice_quiet_ms = s_quiet_run_ms;
            s_voice_peak_rms = rms;
        } else if (rms > s_voice_peak_rms) {
            s_voice_peak_rms = rms;
        }
        s_voice_run_ms += chunk_ms + s_voice_gap_ms;
        s_voice_gap_ms = 0;
        s_quiet_run_ms = 0;
        return;
    }

    s_quiet_run_ms += chunk_ms;
    if (s_quiet_run_ms > 2000) {
        s_quiet_run_ms = 2000;
    }

    if (s_voice_run_ms > 0) {
        s_voice_gap_ms += chunk_ms;
        if (s_voice_gap_ms > WAKE_WORD_SPEECH_GAP_RESET_MS) {
            s_prev_voice_peak_rms = s_voice_peak_rms;
            s_prev_voice_run_ms = s_voice_run_ms;
            s_prev_pre_voice_quiet_ms = s_pre_voice_quiet_ms;
            s_prev_voice_end_ms = esp_timer_get_time() / 1000;
            s_voice_run_ms = 0;
            s_voice_gap_ms = 0;
            s_pre_voice_quiet_ms = s_quiet_run_ms;
            s_voice_peak_rms = 0;
        }
    }
}

static bool wake_word_gate_accepts(float prob, const char **reason)
{
    int64_t now_ms = esp_timer_get_time() / 1000;

    int peak_rms = s_voice_peak_rms;
    int voice_ms = s_voice_run_ms;
    int pre_quiet_ms = s_pre_voice_quiet_ms;
    if (voice_ms == 0 && s_prev_voice_end_ms > 0 &&
        now_ms - s_prev_voice_end_ms <= WAKE_WORD_SEGMENT_HOLD_MS) {
        peak_rms = s_prev_voice_peak_rms;
        voice_ms = s_prev_voice_run_ms;
        pre_quiet_ms = s_prev_pre_voice_quiet_ms;
    }

    if (s_last_accept_ms > 0 && now_ms - s_last_accept_ms < WAKE_WORD_ACCEPT_COOLDOWN_MS) {
        *reason = "cooldown";
        return false;
    }
    float accept_prob = (s_applied_threshold > 0.0f) ? s_applied_threshold : s_target_threshold;
    if (prob < accept_prob) {
        *reason = "low_prob";
        return false;
    }
    if (peak_rms < WAKE_WORD_MIN_PEAK_RMS) {
        *reason = "low_peak";
        return false;
    }
    if (prob >= WAKE_WORD_HIGH_CONF_PROB &&
        voice_ms >= WAKE_WORD_HIGH_CONF_MIN_VOICE_MS) {
        s_last_accept_ms = now_ms;
        *reason = "accepted_high_conf";
        return true;
    }
    /* A strong MultiNet hit is authoritative even when the simple RMS gate
     * was held open by a noisy mic. Only lower-confidence matches need the
     * duration/pre-quiet safeguards below. */
    if (prob >= WAKE_WORD_STRONG_PEAK_PROB && peak_rms >= WAKE_WORD_STRONG_PEAK_RMS) {
        s_last_accept_ms = now_ms;
        *reason = "accepted_strong_peak";
        return true;
    }
    if (voice_ms > WAKE_WORD_MAX_VOICE_RUN_MS) {
        *reason = "continuous_speech";
        return false;
    }
    if (voice_ms < WAKE_WORD_MIN_VOICE_RUN_MS) {
        *reason = "too_short";
        return false;
    }
    if (pre_quiet_ms < WAKE_WORD_MIN_PRE_QUIET_MS) {
        *reason = "no_pre_quiet";
        return false;
    }

    s_last_accept_ms = now_ms;
    *reason = "accepted";
    return true;
}

static esp_err_t wake_word_register_commands(void)
{
    esp_err_t ret = esp_mn_commands_alloc(s_multinet, s_model_data);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to alloc MultiNet commands: 0x%x", ret);
        return ret;
    }

    ret = esp_mn_commands_add(WAKE_WORD_COMMAND_ID, WAKE_WORD_COMMAND_TEXT);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to add wake command '%s': 0x%x", WAKE_WORD_COMMAND_TEXT, ret);
        return ret;
    }

    /* 同一 command_id 注册变体发音，命中任意一个都算唤醒。 */
    ret = esp_mn_commands_add(WAKE_WORD_COMMAND_ID, WAKE_WORD_COMMAND_TEXT_ALT);
    if (ret != ESP_OK) {
        ESP_LOGW(TAG, "Skipping alt wake phrase '%s': 0x%x", WAKE_WORD_COMMAND_TEXT_ALT, ret);
    }

    int decoys_added = 0;
    int decoys_total = sizeof(s_decoy_commands) / sizeof(s_decoy_commands[0]);
    for (int i = 0; i < decoys_total; i++) {
        ret = esp_mn_commands_add(WAKE_WORD_DECOY_COMMAND_ID_BASE + i, (char *)s_decoy_commands[i]);
        if (ret == ESP_OK) {
            decoys_added++;
        } else {
            ESP_LOGW(TAG, "Skipping decoy command '%s': 0x%x", s_decoy_commands[i], ret);
        }
    }

    esp_mn_error_t *errors = esp_mn_commands_update();
    if (errors && errors->num > 0) {
        ESP_LOGW(TAG, "MultiNet reported %d command update errors", errors->num);
    }

    ESP_LOGI(TAG, "Wake command '%s' registered with %d/%d decoy commands",
             WAKE_WORD_COMMAND_TEXT, decoys_added, decoys_total);
    return ESP_OK;
}

static float wake_word_clamp_threshold(float threshold)
{
    if (threshold < WAKE_WORD_MIN_THRESHOLD) return WAKE_WORD_MIN_THRESHOLD;
    if (threshold > WAKE_WORD_MAX_THRESHOLD) return WAKE_WORD_MAX_THRESHOLD;
    return threshold;
}

static void wake_word_apply_threshold_if_needed(void)
{
    if (!s_multinet || !s_model_data) {
        return;
    }
    float target = wake_word_clamp_threshold(s_target_threshold);
    if (s_applied_threshold < 0.0f || fabsf(target - s_applied_threshold) > 0.001f) {
        float prev = s_applied_threshold;
        s_multinet->set_det_threshold(s_model_data, target);
        s_applied_threshold = target;
        if (prev < 0.0f) {
            ESP_LOGI(TAG, "Wake word threshold applied: %.2f", target);
        } else {
            ESP_LOGI(TAG, "Wake word threshold applied: %.2f -> %.2f", prev, target);
        }
    }
}

void wake_word_set_threshold(float threshold)
{
    float clamped = wake_word_clamp_threshold(threshold);
    s_target_threshold = clamped;
    ESP_LOGI(TAG, "Wake word target threshold set: %.2f", clamped);
}

float wake_word_get_threshold(void)
{
    return wake_word_clamp_threshold(s_target_threshold);
}

int wake_word_get_noise_floor_rms(void)
{
    return s_noise_floor_rms;
}

esp_err_t wake_word_init(void)
{
    /* 从 model 分区加载模型 */
    srmodel_list_t *models = esp_srmodel_init("model");
    if (!models || models->num == 0) {
        ESP_LOGE(TAG, "Failed to load SR models from partition");
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "Loaded %d SR models", models->num);

    /* 找中文 MultiNet 模型 */
    char *mn_name = esp_srmodel_filter(models, ESP_MN_PREFIX, "cn");
    if (!mn_name) {
        ESP_LOGW(TAG, "No CN MultiNet, trying any language");
        mn_name = esp_srmodel_filter(models, ESP_MN_PREFIX, NULL);
    }
    if (!mn_name) {
        ESP_LOGE(TAG, "No MultiNet model found");
        return ESP_FAIL;
    }
    ESP_LOGI(TAG, "Using MultiNet: %s", mn_name);

    s_multinet = esp_mn_handle_from_name(mn_name);
    if (!s_multinet) {
        ESP_LOGE(TAG, "Failed to get MultiNet handle for %s", mn_name);
        return ESP_FAIL;
    }

    /* 创建模型实例, 6 秒超时 */
    s_model_data = s_multinet->create(mn_name, 6000);
    if (!s_model_data) {
        ESP_LOGE(TAG, "Failed to create MultiNet instance");
        return ESP_FAIL;
    }

    /* 应用目标阈值，配合负类和声学门平衡灵敏度与误触发。 */
    s_applied_threshold = -1.0f;
    wake_word_apply_threshold_if_needed();

    /* 注册 "你好Aura" 和一组负类命令，避免单命令强制匹配。 */
    if (wake_word_register_commands() != ESP_OK) {
        return ESP_FAIL;
    }

    int feed_size = s_multinet->get_samp_chunksize(s_model_data);
    ESP_LOGI(TAG, "Wake word '你好Aura' ready, feed chunk: %d samples, threshold=%.2f",
             feed_size, wake_word_get_threshold());

    /* 分配环形缓冲区 (PSRAM) */
    s_ring_buf = heap_caps_malloc(RING_BUF_SAMPLES * sizeof(int16_t), MALLOC_CAP_SPIRAM);
    if (!s_ring_buf) {
        ESP_LOGE(TAG, "Failed to alloc ring buffer (%d bytes)", RING_BUF_SAMPLES * 2);
        /* 不致命，唤醒词检测仍可用，只是没有残留音频 */
    } else {
        memset(s_ring_buf, 0, RING_BUF_SAMPLES * sizeof(int16_t));
        ESP_LOGI(TAG, "Ring buffer: %d samples (%d sec)", RING_BUF_SAMPLES, RING_BUF_SECONDS);
    }

    s_running = true;
    wake_word_reset_gate_state();
    return ESP_OK;
}

void wake_word_feed(const int16_t *pcm, int samples)
{
    if (!s_multinet || !s_model_data || !s_running) {
        return;
    }
    wake_word_apply_threshold_if_needed();

    /* 存入环形缓冲区 */
    if (s_ring_buf && samples > 0) {
        for (int i = 0; i < samples; i++) {
            s_ring_buf[s_ring_write_pos] = pcm[i];
            s_ring_write_pos = (s_ring_write_pos + 1) % RING_BUF_SAMPLES;
        }
        s_ring_total_written += samples;
    }

    static int feed_count = 0;
    feed_count++;
    if (feed_count % 100 == 1) {
        ESP_LOGI(TAG, "feed #%d, %d samples, first=[%d,%d,%d]",
                 feed_count, samples, pcm[0], pcm[1], pcm[2]);
    }

    int chunk_ms = (samples * 1000 + 16000 - 1) / 16000;
    int rms = wake_word_pcm_rms(pcm, samples);
    if (s_noise_floor_rms == 0) {
        s_noise_floor_rms = rms;
    } else if (rms < s_noise_floor_rms) {
        s_noise_floor_rms = (s_noise_floor_rms * 3 + rms) / 4;
    } else if (rms < WAKE_WORD_VOICE_RMS_THRESHOLD) {
        s_noise_floor_rms = (s_noise_floor_rms * 31 + rms) / 32;
    }
    wake_word_update_gate_state(rms, chunk_ms);

    esp_mn_state_t state = s_multinet->detect(s_model_data, (int16_t *)pcm);

    if (state == ESP_MN_STATE_DETECTED) {
        esp_mn_results_t *result = s_multinet->get_results(s_model_data);
        if (result && result->num > 0) {
            int command_id = result->command_id[0];
            int phrase_id = result->phrase_id[0];
            float prob = result->prob[0];
            const char *recognized = result->string[0] ? result->string : "";
            const char *gate_reason = "not_wake_command";
            float thr = (s_applied_threshold > 0.0f) ? s_applied_threshold : s_target_threshold;
            if (command_id == WAKE_WORD_COMMAND_ID && wake_word_gate_accepts(prob, &gate_reason)) {
                ESP_LOGI(TAG, "*** WAKE WORD DETECTED! id=%d phrase=%d prob=%.3f thr=%.2f rms=%d peak=%d voice=%dms pre_quiet=%dms text='%s' ***",
                         command_id, phrase_id, prob, thr, rms, s_voice_peak_rms, s_voice_run_ms,
                         s_pre_voice_quiet_ms, recognized);
                /* 记录检测时刻的写入位置 */
                s_ring_detect_pos = s_ring_write_pos;
                s_detected = true;
            } else {
                ESP_LOGI(TAG, "Wake word rejected: id=%d phrase=%d prob=%.3f thr=%.2f rms=%d peak=%d voice=%dms pre_quiet=%dms reason=%s text='%s'",
                         command_id, phrase_id, prob, thr, rms, s_voice_peak_rms, s_voice_run_ms,
                         s_pre_voice_quiet_ms, gate_reason, recognized);
            }
        }
        s_multinet->clean(s_model_data);
        wake_word_reset_gate_state();
    } else if (state == ESP_MN_STATE_TIMEOUT) {
        s_multinet->clean(s_model_data);
        wake_word_reset_gate_state();
    }
}

bool wake_word_detected(void)
{
    if (s_detected) {
        s_detected = false;
        return true;
    }
    return false;
}

void wake_word_start(void)
{
    s_running = true;
    if (s_multinet && s_model_data) {
        s_multinet->clean(s_model_data);
        wake_word_apply_threshold_if_needed();
    }
    /* 重置 ring buffer 状态 */
    s_ring_write_pos = 0;
    s_ring_total_written = 0;
    wake_word_reset_gate_state();
    ESP_LOGI(TAG, "Wake word detection started");
}

void wake_word_stop(void)
{
    s_running = false;
    ESP_LOGI(TAG, "Wake word detection stopped");
}

int wake_word_get_feed_size(void)
{
    if (!s_multinet || !s_model_data) {
        return 512;  /* 安全默认值 */
    }
    return s_multinet->get_samp_chunksize(s_model_data);
}

int wake_word_get_trailing_audio(int16_t *out_buf, int max_samples)
{
    if (!s_ring_buf || s_ring_total_written == 0) {
        return 0;
    }

    /*
     * 检测时刻 s_ring_detect_pos 是 "豆豆" 刚说完的位置。
     * 但 MultiNet detect() 有延迟——它在消耗完唤醒词的最后一个 chunk 后才返回检测结果，
     * 所以 s_ring_detect_pos 实际上已经是唤醒词结束后的位置。
     *
     * 我们不需要唤醒词本身的音频（服务器 ASR 不需要听到 "豆豆"），
     * 但检测到唤醒词之后、到我们调用此函数之间，可能还有几个 chunk 的新音频
     * 被 feed 了进来（因为 feed 是在检测 loop 里持续调用的）。
     *
     * 实际上：检测到后我们立刻跳出了 feed 循环（wake_word_detected() 返回 true 后 continue），
     * 所以 s_ring_detect_pos ≈ 当前 s_ring_write_pos。残留音频很少甚至没有。
     *
     * 但为了安全，还是把从 detect_pos 到 write_pos 之间的数据取出来。
     */
    int available;
    if (s_ring_write_pos >= s_ring_detect_pos) {
        available = s_ring_write_pos - s_ring_detect_pos;
    } else {
        available = RING_BUF_SAMPLES - s_ring_detect_pos + s_ring_write_pos;
    }

    if (available <= 0) {
        return 0;
    }
    if (available > max_samples) {
        /* 只取最后 max_samples */
        int skip = available - max_samples;
        s_ring_detect_pos = (s_ring_detect_pos + skip) % RING_BUF_SAMPLES;
        available = max_samples;
    }

    /* 从 ring buffer 拷贝 */
    int pos = s_ring_detect_pos;
    for (int i = 0; i < available; i++) {
        out_buf[i] = s_ring_buf[pos];
        pos = (pos + 1) % RING_BUF_SAMPLES;
    }

    ESP_LOGI(TAG, "Trailing audio: %d samples (%.1f ms)",
             available, available * 1000.0f / 16000);
    return available;
}

void wake_word_clear_ring_buffer(void)
{
    s_ring_write_pos = 0;
    s_ring_total_written = 0;
    s_ring_detect_pos = 0;
}
