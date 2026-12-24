// OHOS implementation of the shared audio backend (see platform/Audio.h).
// OHAudio renderer per stream, engine pushes into a ring buffer and OHAudio
// pulls through its write-data callback (same push/pull split as SDL's
// SDL_AudioStream).
#include "platform/Audio.h"

#include <ohaudio/native_audiorenderer.h>
#include <ohaudio/native_audiostreambuilder.h>
#include <hilog/log.h>

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <pthread.h>

#undef LOG_DOMAIN
#undef LOG_TAG
#define LOG_DOMAIN 0x3200
#define LOG_TAG "nimbus_audio"

#define AUDIO_LOGI(fmt, ...) OH_LOG_INFO(LOG_APP, fmt, ##__VA_ARGS__)

namespace nimbus::platform {

namespace {

// ─── Ring buffer ────────────────────────────────────────────────
class RingBuf {
    uint8_t* buf_ = nullptr;
    size_t cap_ = 0;
    size_t rpos_ = 0; // OHAudio reads
    size_t wpos_ = 0; // write appends
    size_t total_written_ = 0;
    size_t total_read_ = 0;
    pthread_mutex_t mtx_ = PTHREAD_MUTEX_INITIALIZER;

public:
    ~RingBuf() {
        free(buf_);
        pthread_mutex_destroy(&mtx_);
    }
    void alloc(size_t cap) {
        buf_ = static_cast<uint8_t*>(malloc(cap));
        cap_ = buf_ ? cap : 0;
        AUDIO_LOGI("RingBuf alloc: %{public}zu bytes (%.1fms @44.1kHz/16bit/stereo)",
                   cap_, cap_ * 1000.0 / (44100 * 4));
    }

    size_t capacity() const { return cap_; }

    // Non-blocking read from callback
    size_t readNB(uint8_t* dst, size_t want) {
        if (!cap_ || pthread_mutex_trylock(&mtx_) != 0) return 0;
        size_t avail = (wpos_ >= rpos_) ? (wpos_ - rpos_) : (cap_ - rpos_ + wpos_);
        size_t n = want < avail ? want : avail;
        if (n == 0) {
            pthread_mutex_unlock(&mtx_);
            return 0;
        }
        size_t tail = cap_ - rpos_;
        if (n <= tail) {
            memcpy(dst, buf_ + rpos_, n);
        } else {
            memcpy(dst, buf_ + rpos_, tail);
            memcpy(dst + tail, buf_, n - tail);
        }
        rpos_ = (rpos_ + n) % cap_;
        total_read_ += n;
        pthread_mutex_unlock(&mtx_);
        return n;
    }

    // Blocking write — return false if not enough space
    bool write(const uint8_t* src, size_t len) {
        if (!cap_) return false;
        pthread_mutex_lock(&mtx_);
        size_t avail = (wpos_ >= rpos_) ? (wpos_ - rpos_) : (cap_ - rpos_ + wpos_);
        size_t free_bytes = cap_ - avail - 1;
        if (len > free_bytes) {
            pthread_mutex_unlock(&mtx_);
            return false;
        }
        size_t tail = cap_ - wpos_;
        if (len <= tail) {
            memcpy(buf_ + wpos_, src, len);
        } else {
            memcpy(buf_ + wpos_, src, tail);
            memcpy(buf_, src + tail, len - tail);
        }
        wpos_ = (wpos_ + len) % cap_;
        total_written_ += len;
        pthread_mutex_unlock(&mtx_);
        return true;
    }

    size_t queued() {
        if (!cap_) return 0;
        pthread_mutex_lock(&mtx_);
        size_t q = (wpos_ >= rpos_) ? (wpos_ - rpos_) : (cap_ - rpos_ + wpos_);
        pthread_mutex_unlock(&mtx_);
        return q;
    }
    void clear() {
        if (!cap_) return;
        pthread_mutex_lock(&mtx_);
        rpos_ = wpos_ = 0;
        pthread_mutex_unlock(&mtx_);
    }
    void dumpStats() {
        if (!cap_) return;
        AUDIO_LOGI("RingBuf: cap=%{public}zu written=%{public}zu read=%{public}zu queued=%{public}zu",
                   cap_, total_written_, total_read_, queued());
    }
};

} // namespace

class OhosAudioStream final : public AudioStream {
public:
    OhosAudioStream(const AudioFormat& format, int buffer_count)
        : format_(format),
          sample_rate_(format.sample_rate),
          channels_(format.channels),
          bps_(format.bits_per_sample),
          frame_bytes_(format.bits_per_sample * format.channels / 8),
          buffer_limit_count_(buffer_count),
          id_(next_id_.fetch_add(1)) {
        AUDIO_LOGI("[%{public}d] CREATE: rate=%{public}d ch=%{public}d bps=%{public}d buflimit=%{public}d",
                   id_, sample_rate_, channels_, bps_, buffer_limit_count_);
    }

    ~OhosAudioStream() override {
        AUDIO_LOGI("[%{public}d] DESTROY: append=%{public}d cb=%{public}d under=%{public}d lock=%{public}d",
                   id_, append_count_, cb_count_, cb_underrun_, cb_lock_fail_);
        ring_.dumpStats();
        stop();
        if (renderer_) OH_AudioRenderer_Release(renderer_);
    }

    bool init() {
        if (sample_rate_ <= 0 || channels_ <= 0 || frame_bytes_ <= 0 ||
            (bps_ != 8 && bps_ != 16 && bps_ != 32))
            return false;
        if (format_.is_float && bps_ != 32) return false;

        // 2s buffer — WMV large frames (4k-6k samples) need more room
        size_t buf_size = size_t(sample_rate_) * size_t(frame_bytes_) * 2;
        ring_.alloc(buf_size);

        OH_AudioStreamBuilder* builder = nullptr;
        OH_AudioStreamBuilder_Create(&builder, AUDIOSTREAM_TYPE_RENDERER);
        OH_AudioStreamBuilder_SetSamplingRate(builder, sample_rate_);
        OH_AudioStreamBuilder_SetChannelCount(builder, channels_);
        OH_AudioStream_SampleFormat oh_fmt = (bps_ == 8)  ? AUDIOSTREAM_SAMPLE_U8
                                             : (bps_ == 32) ? (format_.is_float
                                                                   ? AUDIOSTREAM_SAMPLE_F32LE
                                                                   : AUDIOSTREAM_SAMPLE_S32LE)
                                                            : AUDIOSTREAM_SAMPLE_S16LE;
        OH_AudioStreamBuilder_SetSampleFormat(builder, oh_fmt);
        OH_AudioStreamBuilder_SetEncodingType(builder, AUDIOSTREAM_ENCODING_TYPE_RAW);
        OH_AudioStreamBuilder_SetLatencyMode(builder, AUDIOSTREAM_LATENCY_MODE_FAST);
        OH_AudioStreamBuilder_SetRendererInfo(builder, AUDIOSTREAM_USAGE_MUSIC);
        OH_AudioStreamBuilder_SetRendererWriteDataCallback(builder, OnWriteData, this);
        OH_AudioStreamBuilder_GenerateRenderer(builder, &renderer_);
        OH_AudioStreamBuilder_Destroy(builder);

        AUDIO_LOGI("[%{public}d] Init: fmt=%{public}d bufSize=%{public}zu",
                   id_, int(oh_fmt), buf_size);
        return renderer_ != nullptr;
    }

    static OH_AudioData_Callback_Result OnWriteData(OH_AudioRenderer*, void* userData, void* buffer,
                                                    int32_t length) {
        auto* self = static_cast<OhosAudioStream*>(userData);
        self->cb_count_++;

        size_t got = self->ring_.readNB(static_cast<uint8_t*>(buffer), size_t(length));
        if (got == 0) {
            // 无数据：填静音。绝不返回 INVALID（会导致系统重复回调，浪费 CPU）
            memset(buffer, 0, size_t(length));
            self->cb_lock_fail_++;
        } else if (got < size_t(length)) {
            memset(static_cast<uint8_t*>(buffer) + got, 0, size_t(length) - got);
            self->cb_underrun_++;
        }
        return AUDIO_DATA_CALLBACK_RESULT_VALID;
    }

    void play() override {
        if (playing_ || !renderer_) return;
        OH_AudioRenderer_Start(renderer_);
        playing_ = true;
    }
    void pause() override {
        if (!playing_ || !renderer_) return;
        OH_AudioRenderer_Pause(renderer_);
        playing_ = false;
    }
    void stop() override {
        playing_ = false;
        if (renderer_) {
            OH_AudioRenderer_Stop(renderer_);
            OH_AudioRenderer_Flush(renderer_);
        }
        ring_.clear();
    }
    void reset() override { stop(); }
    bool is_playing() const override { return playing_; }

    void set_volume(float volume) override {
        volume_ = volume;
        if (renderer_) OH_AudioRenderer_SetVolume(renderer_, volume);
    }
    float volume() const override { return volume_; }
    void set_pan(float pan) override { pan_ = pan; }
    float pan() const override { return pan_; }
    void set_position(float, float, float) override {}

    bool write(const void* data, size_t bytes) override {
        if (bytes == 0 || !data) return false;
        const bool ok = ring_.write(static_cast<const uint8_t*>(data), bytes);
        append_count_++;
        return ok;
    }
    size_t queued_bytes() const override { return const_cast<RingBuf&>(ring_).queued(); }
    bool is_buffer_valid() const override {
        if (buffer_limit_count_ <= 0) return true;
        const size_t q = const_cast<RingBuf&>(ring_).queued();
        const size_t slot = slot_bytes();
        if (slot == 0) return q == 0;
        return (q / slot) < size_t(buffer_limit_count_);
    }
    int remain_buffers() const override {
        const size_t q = const_cast<RingBuf&>(ring_).queued();
        const size_t slot = slot_bytes();
        if (slot == 0) return 0;
        return int(q / slot);
    }
    uint64_t current_play_samples() const override {
        const size_t q = const_cast<RingBuf&>(ring_).queued();
        return frame_bytes_ > 0 ? uint64_t(q / size_t(frame_bytes_)) : 0;
    }
private:
    size_t slot_bytes() const { return size_t(frame_bytes_) * size_t(sample_rate_ / 20); }

    AudioFormat format_;
    bool playing_ = false;
    float volume_ = 1.0f;
    float pan_ = 0.0f;
    int sample_rate_ = 0;
    int channels_ = 0;
    int bps_ = 0;
    int frame_bytes_ = 0;
    OH_AudioRenderer* renderer_ = nullptr;
    mutable RingBuf ring_;
    int buffer_limit_count_ = 0;
    int append_count_ = 0;
    int cb_count_ = 0;
    int cb_underrun_ = 0;
    int cb_lock_fail_ = 0;
    int id_ = 0;
    static std::atomic<int> next_id_;
};

std::atomic<int> OhosAudioStream::next_id_{0};


bool audio_open(const AudioFormat* device_format, int freq_hint) {
    AUDIO_LOGI("audio_open: freq_hint=%{public}d device_format=%{public}s",
               freq_hint, device_format ? "custom" : "default");
    return true;
}

void audio_close() {
    AUDIO_LOGI("audio_close");
}


size_t audio_device_period_frames() { return 0; }

void audio_set_postmix_callback(AudioPostMixCallback callback, void* user) {
    // OHAudio renders each stream independently; there is no device-level mix hook.
    (void)callback;
    (void)user;
}

std::unique_ptr<AudioStream> audio_create_stream(const AudioFormat& format, int buffer_count) {
    AUDIO_LOGI("audio_create_stream: rate=%{public}d ch=%{public}d bps=%{public}d count=%{public}d",
               format.sample_rate, format.channels, format.bits_per_sample, buffer_count);
    auto stream = std::make_unique<OhosAudioStream>(format, buffer_count);
    if (!stream->init()) return nullptr;
    return stream;
}

} // namespace nimbus::platform
