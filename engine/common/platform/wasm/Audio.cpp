// Emscripten implementation of the shared audio backend (see platform/Audio.h).
// OpenAL -> Web Audio API. Buffers are queued on one AL source per stream and
// the buffer pool grows instead of dropping frames when the queue fills up.
#include "platform/Audio.h"

#include <AL/al.h>
#include <AL/alc.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

namespace nimbus::platform {

namespace {

ALCdevice* g_al_device = nullptr;
ALCcontext* g_al_context = nullptr;
std::atomic<bool> g_al_inited{false};
std::mutex g_al_init_mtx;

void ensure_al_context() {
    if (g_al_context && alcGetCurrentContext() != g_al_context)
        alcMakeContextCurrent(g_al_context);
}

bool init_openal() {
    std::lock_guard<std::mutex> lk(g_al_init_mtx);
    if (g_al_inited.load()) return true;
    g_al_device = alcOpenDevice(nullptr);
    if (!g_al_device) {
        std::fprintf(stderr, "[openal] alcOpenDevice failed\n");
        return false;
    }
    g_al_context = alcCreateContext(g_al_device, nullptr);
    if (!g_al_context) {
        alcCloseDevice(g_al_device);
        g_al_device = nullptr;
        std::fprintf(stderr, "[openal] alcCreateContext failed\n");
        return false;
    }
    alcMakeContextCurrent(g_al_context);
    g_al_inited.store(true);
    return true;
}

class WasmAudioStream final : public AudioStream {
public:
    WasmAudioStream(const AudioFormat& format, int buffer_count)
        : sample_rate_(format.sample_rate),
          channels_(format.channels),
          bits_(format.bits_per_sample),
          is_float_(format.is_float),
          frame_bytes_(format.frame_bytes()),
          requested_slots_(buffer_count > 0 ? size_t(buffer_count) : 16) {
        if (channels_ == 1) {
            if (bits_ == 8 && !is_float_) {
                al_format_ = AL_FORMAT_MONO8;
            } else {
                al_format_ = AL_FORMAT_MONO16;
                needs_convert_ = !(bits_ == 16 && !is_float_);
            }
        } else if (channels_ == 2) {
            if (bits_ == 8 && !is_float_) {
                al_format_ = AL_FORMAT_STEREO8;
            } else {
                al_format_ = AL_FORMAT_STEREO16;
                needs_convert_ = !(bits_ == 16 && !is_float_);
            }
        } else {
            format_ok_ = false;
        }
    }

    ~WasmAudioStream() override {
        stop();
        std::lock_guard<std::mutex> lk(mtx_);
        if (!g_al_inited.load()) return;
        ensure_al_context();
        if (source_) {
            alDeleteSources(1, &source_);
            source_ = 0;
        }
        if (!buf_ids_.empty()) {
            alDeleteBuffers(static_cast<ALsizei>(buf_ids_.size()), buf_ids_.data());
            buf_ids_.clear();
        }
    }

    bool init() {
        if (!format_ok_ || sample_rate_ <= 0 || frame_bytes_ <= 0 ||
            !(bits_ == 8 || bits_ == 16 || bits_ == 32))
            return false;
        if (!init_openal()) return false;
        std::lock_guard<std::mutex> lk(mtx_);
        ensure_al_context();
        buf_ids_.assign(requested_slots_, 0);
        buf_src_bytes_.assign(requested_slots_, 0);
        alGenSources(1, &source_);
        if (!source_) return false;
        alGenBuffers(static_cast<ALsizei>(buf_ids_.size()), buf_ids_.data());
        alSourcef(source_, AL_GAIN, 1.0f);
        return true;
    }

    void play() override {
        std::lock_guard<std::mutex> lk(mtx_);
        if (!source_ || !g_al_inited.load()) return;
        ensure_al_context();
        alSourcePlay(source_);
        playing_ = true;
    }

    void pause() override {
        std::lock_guard<std::mutex> lk(mtx_);
        playing_ = false;
        if (!source_ || !g_al_inited.load()) return;
        ensure_al_context();
        alSourcePause(source_);
    }

    void stop() override {
        std::lock_guard<std::mutex> lk(mtx_);
        playing_ = false;
        if (!source_ || !g_al_inited.load()) return;
        ensure_al_context();
        reset_queue_locked();
    }

    void reset() override {
        std::lock_guard<std::mutex> lk(mtx_);
        if (!source_ || !g_al_inited.load()) return;
        ensure_al_context();
        reset_queue_locked();
    }

    bool is_playing() const override {
        std::lock_guard<std::mutex> lk(mtx_);
        if (!source_ || !g_al_inited.load()) return false;
        ensure_al_context();
        ALenum state = 0;
        alGetSourcei(source_, AL_SOURCE_STATE, &state);
        return state == AL_PLAYING;
    }

    void set_volume(float volume) override {
        std::lock_guard<std::mutex> lk(mtx_);
        volume_ = volume;
        if (!source_ || !g_al_inited.load()) return;
        ensure_al_context();
        alSourcef(source_, AL_GAIN, volume);
    }
    float volume() const override { return volume_; }

    void set_pan(float pan) override {
        std::lock_guard<std::mutex> lk(mtx_);
        pan_ = pan;
        if (!source_ || !g_al_inited.load()) return;
        ensure_al_context();
        float p[] = {pan, 0.0f, 0.0f};
        alSourcefv(source_, AL_POSITION, p);
    }
    float pan() const override { return pan_; }

    void set_position(float x, float y, float z) override {
        std::lock_guard<std::mutex> lk(mtx_);
        if (!source_ || !g_al_inited.load()) return;
        ensure_al_context();
        float p[] = {x, y, z};
        alSourcefv(source_, AL_POSITION, p);
    }

    bool write(const void* data, size_t bytes) override {
        if (!data || bytes == 0 || !source_ || !g_al_inited.load() || frame_bytes_ <= 0)
            return false;
        std::lock_guard<std::mutex> lk(mtx_);
        ensure_al_context();
        recycle_processed_locked();

        // If queue is full, grow the buffer pool instead of dropping frames.
        ALint queued = 0;
        alGetSourcei(source_, AL_BUFFERS_QUEUED, &queued);
        if (queued >= static_cast<ALint>(buf_ids_.size())) {
            ALuint extra = 0;
            alGenBuffers(1, &extra);
            if (extra == 0) return false;
            buf_ids_.push_back(extra);
            buf_src_bytes_.push_back(0);
        }

        ++buffer_idx_;
        if (buffer_idx_ >= static_cast<int>(buf_ids_.size())) buffer_idx_ = 0;
        const size_t slot = static_cast<size_t>(buffer_idx_);
        const ALuint bid = buf_ids_[slot];

        const void* al_data = data;
        int al_len = 0;
        size_t src_bytes = bytes;
        std::vector<int16_t> converted;
        if (needs_convert_) {
            const size_t frames = bytes / static_cast<size_t>(frame_bytes_);
            if (frames == 0) return false;
            src_bytes = frames * static_cast<size_t>(frame_bytes_);
            converted.resize(frames * static_cast<size_t>(channels_));
            convert_to_s16(data, converted.data(), converted.size());
            al_data = converted.data();
            al_len = static_cast<int>(converted.size() * sizeof(int16_t));
        } else {
            al_len = static_cast<int>(bytes);
        }

        alBufferData(bid, al_format_, al_data, al_len, sample_rate_);
        alSourceQueueBuffers(source_, 1, &bid);
        buf_src_bytes_[slot] = static_cast<uint32_t>(src_bytes);
        queued_source_bytes_ += src_bytes;

        if (playing_) {
            ALint state = 0;
            alGetSourcei(source_, AL_SOURCE_STATE, &state);
            if (state != AL_PLAYING) alSourcePlay(source_);
        }
        return true;
    }

    size_t queued_bytes() const override {
        std::lock_guard<std::mutex> lk(mtx_);
        if (!source_ || !g_al_inited.load()) return 0;
        ensure_al_context();
        const_cast<WasmAudioStream*>(this)->recycle_processed_locked();
        return queued_source_bytes_;
    }

    bool is_buffer_valid() const override {
        std::lock_guard<std::mutex> lk(mtx_);
        if (!source_ || !g_al_inited.load()) return false;
        ensure_al_context();
        ALint processed = 0, queued = 0;
        alGetSourcei(source_, AL_BUFFERS_PROCESSED, &processed);
        alGetSourcei(source_, AL_BUFFERS_QUEUED, &queued);
        return processed > 0 || queued < static_cast<ALint>(buf_ids_.size());
    }

    int remain_buffers() const override {
        std::lock_guard<std::mutex> lk(mtx_);
        if (!source_ || !g_al_inited.load()) return 0;
        ensure_al_context();
        ALint processed = 0, queued = 0;
        alGetSourcei(source_, AL_BUFFERS_PROCESSED, &processed);
        alGetSourcei(source_, AL_BUFFERS_QUEUED, &queued);
        return queued - processed > 0 ? queued - processed : 0;
    }

    uint64_t current_play_samples() const override {
        std::lock_guard<std::mutex> lk(mtx_);
        if (!source_ || !g_al_inited.load()) return 0;
        ensure_al_context();
        ALint offset = 0;
        alGetSourcei(source_, AL_SAMPLE_OFFSET, &offset);
        return sent_samples_ + (offset > 0 ? uint64_t(offset) : 0);
    }

private:
    void convert_to_s16(const void* data, int16_t* out, size_t samples) const {
        if (bits_ == 32 && is_float_) {
            const float* src = static_cast<const float*>(data);
            for (size_t i = 0; i < samples; ++i) {
                float v = src[i];
                if (v > 1.0f) v = 1.0f;
                else if (v < -1.0f) v = -1.0f;
                out[i] = static_cast<int16_t>(std::lrintf(v * 32767.0f));
            }
        } else if (bits_ == 32) {
            const int32_t* src = static_cast<const int32_t*>(data);
            for (size_t i = 0; i < samples; ++i)
                out[i] = static_cast<int16_t>(src[i] >> 16);
        } else {
            std::memset(out, 0, samples * sizeof(int16_t));
        }
    }

    // Assumes mtx_ held and current context set.
    void recycle_processed_locked() {
        ALint processed = 0;
        alGetSourcei(source_, AL_BUFFERS_PROCESSED, &processed);
        for (ALint i = 0; i < processed; ++i) {
            ALuint b = 0;
            alSourceUnqueueBuffers(source_, 1, &b);
            for (size_t j = 0; j < buf_ids_.size(); ++j) {
                if (buf_ids_[j] == b) {
                    if (frame_bytes_ > 0)
                        sent_samples_ += buf_src_bytes_[j] / static_cast<uint32_t>(frame_bytes_);
                    if (queued_source_bytes_ >= buf_src_bytes_[j])
                        queued_source_bytes_ -= buf_src_bytes_[j];
                    else
                        queued_source_bytes_ = 0;
                    buf_src_bytes_[j] = 0;
                    break;
                }
            }
        }
    }

    // Assumes mtx_ held, context current, source_ valid.
    void reset_queue_locked() {
        // Stop first: detaching AL_BUFFER is only legal while not playing/paused.
        alSourceStop(source_);
        alSourcei(source_, AL_BUFFER, 0);
        buffer_idx_ = -1;
        sent_samples_ = 0;
        queued_source_bytes_ = 0;
        std::fill(buf_src_bytes_.begin(), buf_src_bytes_.end(), 0u);
    }

    int sample_rate_ = 0;
    int channels_ = 0;
    int bits_ = 0;
    bool is_float_ = false;
    int frame_bytes_ = 0;
    size_t requested_slots_ = 16;
    bool format_ok_ = true;
    bool needs_convert_ = false;
    bool playing_ = false;
    float volume_ = 1.0f;
    float pan_ = 0.0f;
    ALenum al_format_ = AL_FORMAT_STEREO16;

    mutable std::mutex mtx_;
    ALuint source_ = 0;
    std::vector<ALuint> buf_ids_;
    std::vector<uint32_t> buf_src_bytes_;
    int buffer_idx_ = -1;
    uint64_t sent_samples_ = 0;
    size_t queued_source_bytes_ = 0;
};

} // namespace

bool audio_open(const AudioFormat* device_format, int freq_hint) {
    (void)device_format;
    (void)freq_hint;
    return init_openal();
}

void audio_close() {
    std::lock_guard<std::mutex> lk(g_al_init_mtx);
    if (g_al_context) {
        if (alcGetCurrentContext() != g_al_context) alcMakeContextCurrent(g_al_context);
        alcMakeContextCurrent(nullptr);
        alcDestroyContext(g_al_context);
        g_al_context = nullptr;
    }
    if (g_al_device) {
        alcCloseDevice(g_al_device);
        g_al_device = nullptr;
    }
    g_al_inited.store(false);
}


size_t audio_device_period_frames() { return 0; }

void audio_set_postmix_callback(AudioPostMixCallback callback, void* user) {
    // OpenAL has no device-level post-mix hook (Web Audio owns the final mix).
    (void)callback;
    (void)user;
}

std::unique_ptr<AudioStream> audio_create_stream(const AudioFormat& format, int buffer_count) {
    auto stream = std::make_unique<WasmAudioStream>(format, buffer_count);
    if (!stream->init()) return nullptr;
    return stream;
}

} // namespace nimbus::platform
