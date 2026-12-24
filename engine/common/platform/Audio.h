#pragma once
// Shared audio output backend (nimbus::platform).
//
// One process-wide output device plus any number of bound PCM streams. The
// concrete backend is chosen per platform by cmake_platform.txt:
//   sdl3/  SDL3 audio device + bound streams (desktop / Android / iOS)
//   ohos/  OHAudio renderers (OHOS)
//   wasm/  Emscripten OpenAL -> Web Audio (Emscripten)
//
// Both engine kernels share this implementation directly: krkr's
// wave/movie sound buffers and artemis's mixed output sink both hold
// AudioStream pointers. No engine types leak in here.
#include <cstddef>
#include <cstdint>
#include <memory>

namespace nimbus::platform {

struct AudioFormat {
    int sample_rate = 0;
    int channels = 0;
    int bits_per_sample = 0; // 8 / 16 / 32
    bool is_float = false;

    int frame_bytes() const { return channels * (bits_per_sample / 8); }
};

/// Open the process-wide output device. `device_format` selects the desired
/// device spec (nullptr = backend default); `freq_hint` seeds the backend's
/// stream pool source rate. Idempotent while the device stays open. Returns
/// false when no output device is available.
bool audio_open(const AudioFormat* device_format = nullptr, int freq_hint = 48000);

/// Close the output device (and any pooled backend streams).
void audio_close();

/// Device output period in frames (0 when the backend cannot report it).
size_t audio_device_period_frames();

/// Device post-mix hook: receives the final mixed float32 interleaved buffer
/// right before it reaches the output device; `device_format` carries the
/// device rate/channels (the sample data itself is always float32). Backends
/// without a device-level mix hook ignore the callback. Fires on the audio
/// thread.
using AudioPostMixCallback = void (*)(void* user, const AudioFormat& device_format,
                                      float* buffer, int frames);
void audio_set_postmix_callback(AudioPostMixCallback callback, void* user);

/// One PCM output stream bound to the shared device. Data written through
/// write() is in the stream's configured format; the backend converts/mixes
/// it as needed.
class AudioStream {
public:
    virtual ~AudioStream() = default;

    virtual void play() = 0;
    virtual void pause() = 0;
    /// Stop playback and discard queued data.
    virtual void stop() = 0;
    /// Discard queued data and reset the playback state.
    virtual void reset() = 0;
    virtual bool is_playing() const = 0;

    virtual void set_volume(float volume) = 0;
    virtual float volume() const = 0;
    virtual void set_pan(float pan) = 0;
    virtual float pan() const = 0;
    virtual void set_position(float x, float y, float z) = 0;

    /// Append PCM bytes in the format given to audio_create_stream(). Returns
    /// false when nothing was queued.
    virtual bool write(const void* data, size_t bytes) = 0;
    /// Bytes currently queued for playback.
    virtual size_t queued_bytes() const = 0;

    /// Queue occupancy relative to the stream's buffer slot count, and the
    /// remaining slot count. (Wave-buffer consumers pace writes with these.)
    virtual bool is_buffer_valid() const = 0;
    virtual int remain_buffers() const = 0;
    /// Playhead / consumed sample counter in the stream's own source samples.
    virtual uint64_t current_play_samples() const = 0;
};

/// Create a stream for `format`. `buffer_count` is the slot count used by the
/// queue accounting (0 = unbounded/default). Returns nullptr when the format
/// is unsupported or no device is available.
std::unique_ptr<AudioStream> audio_create_stream(const AudioFormat& format,
                                                 int buffer_count = 4);

} // namespace nimbus::platform
