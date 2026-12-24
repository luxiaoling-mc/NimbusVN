// SDL3 implementation of the shared audio backend (see platform/Audio.h).
#include "platform/Audio.h"

#include <SDL3/SDL_audio.h>
#include <SDL3/SDL_error.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_log.h>

#include <algorithm>
#include <mutex>
#include <vector>

namespace nimbus::platform {

namespace {

SDL_AudioFormat to_sdl_format(const AudioFormat& format) {
    switch (format.bits_per_sample) {
        case 8:
            return format.is_float ? SDL_AUDIO_UNKNOWN : SDL_AUDIO_S8;
        case 16:
            return format.is_float ? SDL_AUDIO_UNKNOWN : SDL_AUDIO_S16LE;
        case 32:
            return format.is_float ? SDL_AUDIO_F32LE : SDL_AUDIO_S32LE;
        default:
            return SDL_AUDIO_UNKNOWN;
    }
}

SDL_AudioSpec to_sdl_spec(const AudioFormat& format) {
    SDL_AudioSpec spec{};
    spec.format = to_sdl_format(format);
    spec.channels = format.channels;
    spec.freq = format.sample_rate;
    return spec;
}

// 所有音效共用同一个 SDL 播放设备。每个音效各开一个设备会反复重建
// CoreAudio 通路，播语音时能听到明显的断续。
SDL_AudioDeviceID g_device = 0;
// 复用的音频流对象池。频繁创建/销毁 SDL_AudioStream 同样会打断其它正在播放的流。
std::vector<SDL_AudioStream*> g_idle_streams;
constexpr size_t kAudioStreamPool = 8;

std::mutex g_device_mtx;
int g_active_streams = 0;
size_t g_device_period_frames = 0;

struct PostMixHook {
    AudioPostMixCallback callback = nullptr;
    void* user = nullptr;
};
PostMixHook g_postmix;

void SDLCALL sdl_postmix_callback(void* userdata, const SDL_AudioSpec* spec, float* buffer,
                                  int buflen) {
    auto* hook = static_cast<PostMixHook*>(userdata);
    if (!hook || !hook->callback || !spec || !buffer || buflen <= 0) return;
    // SDL 保证 postmix 数据始终是 float32，仅采样率/声道可能随设备变化。
    AudioFormat format;
    format.sample_rate = spec->freq;
    format.channels = spec->channels;
    format.bits_per_sample = 32;
    format.is_float = true;
    const int frame_bytes = format.channels * int(sizeof(float));
    const int frames = frame_bytes > 0 ? buflen / frame_bytes : 0;
    if (frames > 0) hook->callback(hook->user, format, buffer, frames);
}

class SdlAudioStream final : public AudioStream {
public:
    SdlAudioStream(const AudioFormat& format, int buffer_count)
        : format_(format),
          buffer_limit_count_(buffer_count > 0 ? size_t(buffer_count) : 0),
          // 历史口径：SDL 后端的 GetCurrentPlaySamples 一直用 bits*channels 除字节数。
          frame_size_legacy_(format.bits_per_sample * format.channels),
          buffer_sizes_(buffer_limit_count_, 0) {
        spec_ = to_sdl_spec(format);
    }

    ~SdlAudioStream() override {
        stop();
        if (stream_) {
            SDL_SetAudioStreamGetCallback(stream_, nullptr, nullptr);
            SDL_ClearAudioStream(stream_);
            SDL_SetAudioStreamGain(stream_, 1.0f);
            std::lock_guard<std::mutex> lock(g_device_mtx);
            // 放回对象池，下次播放直接复用；池满或设备已关闭才真正销毁。
            if (g_device && g_idle_streams.size() < kAudioStreamPool)
                g_idle_streams.push_back(stream_);
            else
                SDL_DestroyAudioStream(stream_);
        }
    }

    bool init() {
        if (spec_.format == SDL_AUDIO_UNKNOWN || format_.channels <= 0 ||
            format_.sample_rate <= 0)
            return false;
        {
            std::lock_guard<std::mutex> lock(g_device_mtx);
            device_ = g_device;
            if (!device_) return false;
            if (!g_idle_streams.empty()) {
                stream_ = g_idle_streams.back();
                g_idle_streams.pop_back();
            }
        }
        if (!stream_ && device_) {
            stream_ = SDL_CreateAudioStream(&spec_, nullptr);
            if (stream_ && !SDL_BindAudioStream(device_, stream_)) {
                SDL_DestroyAudioStream(stream_);
                stream_ = nullptr;
            }
        }
        if (!stream_ || !SDL_SetAudioStreamFormat(stream_, &spec_, nullptr)) {
            if (stream_) {
                SDL_DestroyAudioStream(stream_);
                stream_ = nullptr;
            }
            return false;
        }
        return true;
    }

    void play() override {
        if (playing_) return;
        // 所有缓冲区共用播放设备，用引用计数决定何时真正暂停/恢复设备。
        // 通过增益静音会让 @wvoice 依赖的播放状态错乱，因此只在没有活动流时暂停设备。
        {
            std::lock_guard<std::mutex> lk(g_device_mtx);
            ++g_active_streams;
            if (g_active_streams == 1 && g_device) SDL_ResumeAudioDevice(g_device);
        }
        playing_ = true;
    }

    void pause() override {
        if (!playing_) return;
        {
            std::lock_guard<std::mutex> lk(g_device_mtx);
            if (g_active_streams > 0) --g_active_streams;
            if (g_active_streams == 0 && g_device) SDL_PauseAudioDevice(g_device);
        }
        playing_ = false;
    }

    void stop() override {
        pause();
        total_buffer_size_ = 0;
        buffer_idx_ = -1;
        reset();
    }

    void reset() override {
        if (stream_) SDL_ClearAudioStream(stream_);
        queued_ = 0;
        processed_ = 0;
    }

    bool is_playing() const override { return playing_; }

    void set_volume(float volume) override {
        if (stream_) SDL_SetAudioStreamGain(stream_, volume);
        volume_ = volume;
    }

    float volume() const override {
        if (stream_) volume_ = SDL_GetAudioStreamGain(stream_);
        return volume_;
    }

    void set_pan(float pan) override { pan_ = pan; }
    float pan() const override { return pan_; }
    void set_position(float, float, float) override {}

    bool write(const void* data, size_t bytes) override {
        if (bytes == 0 || !data || !stream_) return false;
        std::lock_guard<std::mutex> lk(buffer_mtx_);
        if (buffer_limit_count_ == 0) {
            return SDL_PutAudioStreamData(stream_, data, int(bytes));
        }
        update_queue_data();
        if (queued_ >= int(buffer_limit_count_)) return false;

        ++buffer_idx_;
        if (buffer_idx_ >= int(buffer_limit_count_)) buffer_idx_ = 0;

        SDL_PutAudioStreamData(stream_, data, int(bytes));
        buffer_sizes_[size_t(buffer_idx_)] = uint32_t(bytes);
        total_buffer_size_ += int(bytes);
        return true;
    }

    size_t queued_bytes() const override {
        if (!stream_) return 0;
        const int q = SDL_GetAudioStreamQueued(stream_);
        return q > 0 ? size_t(q) : 0;
    }

    bool is_buffer_valid() const override {
        if (buffer_limit_count_ == 0) return true;
        std::lock_guard<std::mutex> lk(buffer_mtx_);
        if (!stream_) return false;
        update_queue_data();
        if (processed_ > 0) return true;
        return (processed_ + queued_) < int(buffer_limit_count_);
    }

    int remain_buffers() const override {
        if (buffer_limit_count_ == 0) return 0;
        std::lock_guard<std::mutex> lk(buffer_mtx_);
        if (!stream_) return 0;
        update_queue_data();
        return queued_;
    }

    uint64_t current_play_samples() const override {
        if (!stream_ || frame_size_legacy_ <= 0) return 0;
        const int q = SDL_GetAudioStreamQueued(stream_);
        return q > 0 ? uint64_t(q / frame_size_legacy_) : 0;
    }

private:
    void update_queue_data() const {
        if (!stream_ || buffer_limit_count_ == 0) return;
        int data_var = SDL_GetAudioStreamQueued(stream_);
        const int new_size = data_var;
        int idx_var = buffer_idx_;
        if (idx_var < 0) return;
        if (data_var < frame_size_legacy_) {
            queued_ = 0;
        } else {
            queued_ = 0;
            while (data_var > 0) {
                data_var -= int(buffer_sizes_[size_t(idx_var)]);
                idx_var--;
                if (idx_var < 0) idx_var = int(buffer_limit_count_) - 1;
                queued_++;
            }
        }

        const int old_total = total_buffer_size_;
        total_buffer_size_ = new_size - data_var;
        data_var = old_total;
        idx_var = buffer_idx_;
        processed_ = -queued_;
        while (data_var > 0) {
            data_var -= int(buffer_sizes_[size_t(idx_var)]);
            idx_var--;
            if (idx_var < 0) idx_var = int(buffer_limit_count_) - 1;
            processed_++;
        }
    }

    AudioFormat format_;
    SDL_AudioSpec spec_{};
    SDL_AudioDeviceID device_ = 0;
    SDL_AudioStream* stream_ = nullptr;
    size_t buffer_limit_count_ = 0;
    int frame_size_legacy_ = 0;
    mutable std::vector<uint32_t> buffer_sizes_;
    mutable int buffer_idx_ = -1;
    mutable int total_buffer_size_ = 0;
    mutable int queued_ = 0;
    mutable int processed_ = 0;
    mutable std::mutex buffer_mtx_;
    bool playing_ = false;
    mutable float volume_ = 1.0f;
    float pan_ = 0.0f;
};

} // namespace

bool audio_open(const AudioFormat* device_format, int freq_hint) {
    std::lock_guard<std::mutex> lock(g_device_mtx);
    if (g_device) return true;

    if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        SDL_Log("Couldn't init SDL audio subsystem: %s", SDL_GetError());
        return false;
    }

    SDL_AudioSpec want{};
    const SDL_AudioSpec* want_ptr = nullptr;
    if (device_format) {
        want = to_sdl_spec(*device_format);
        if (want.format == SDL_AUDIO_UNKNOWN || want.channels <= 0 || want.freq <= 0) {
            SDL_Log("Couldn't open audio device: unsupported format");
            return false;
        }
        want_ptr = &want;
    }

    g_device = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, want_ptr);
    if (!g_device) {
        SDL_Log("Couldn't open default audio device: %s", SDL_GetError());
        return false;
    }
    // 设备在有流播放时才恢复，避免空转。
    SDL_PauseAudioDevice(g_device);

    int frames = 0;
    SDL_AudioSpec got{};
    if (SDL_GetAudioDeviceFormat(g_device, &got, &frames) && frames > 0)
        g_device_period_frames = size_t(frames);
    else
        g_device_period_frames = 0;

    SDL_AudioSpec source{};
    source.format = SDL_AUDIO_S16LE;
    source.channels = 2;
    source.freq = freq_hint > 0 ? freq_hint : 48000;
    for (size_t i = 0; i < kAudioStreamPool; ++i) {
        SDL_AudioStream* stream = SDL_CreateAudioStream(&source, nullptr);
        if (!stream) break;
        if (!SDL_BindAudioStream(g_device, stream)) {
            SDL_DestroyAudioStream(stream);
            break;
        }
        g_idle_streams.push_back(stream);
    }
    g_active_streams = 0;
    return true;
}

void audio_close() {
    std::lock_guard<std::mutex> lock(g_device_mtx);
    if (g_device) SDL_SetAudioPostmixCallback(g_device, nullptr, nullptr);
    g_postmix.callback = nullptr;
    g_postmix.user = nullptr;
    for (auto* stream : g_idle_streams) SDL_DestroyAudioStream(stream);
    g_idle_streams.clear();
    if (g_device) SDL_CloseAudioDevice(g_device);
    g_device = 0;
    g_active_streams = 0;
    g_device_period_frames = 0;
}


size_t audio_device_period_frames() {
    std::lock_guard<std::mutex> lock(g_device_mtx);
    return g_device_period_frames;
}

void audio_set_postmix_callback(AudioPostMixCallback callback, void* user) {
    std::lock_guard<std::mutex> lock(g_device_mtx);
    g_postmix.callback = callback;
    g_postmix.user = user;
    if (g_device) {
        SDL_SetAudioPostmixCallback(g_device, callback ? &sdl_postmix_callback : nullptr,
                                    callback ? &g_postmix : nullptr);
    }
}

std::unique_ptr<AudioStream> audio_create_stream(const AudioFormat& format, int buffer_count) {
    auto stream = std::make_unique<SdlAudioStream>(format, buffer_count);
    if (!stream->init()) return nullptr;
    return stream;
}

} // namespace nimbus::platform
