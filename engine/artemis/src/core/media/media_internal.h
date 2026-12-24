#pragma once
// core/media INTERNAL declarations — not a public contract. "Small interface, big file": the public media headers keep only what their call...
#include <cstdint>
#include <memory>
#include <string>
#include <vector>


struct OggVorbis_File;

namespace oa::media {

// ---------------------------------------------------------------------------
// §1 decode-source seam — whole-file video backends.
// ---------------------------------------------------------------------------
class VideoSource {
public:
    virtual ~VideoSource() = default;

    /// Displayed (picture) width of the decoded frames.
    virtual int width() const = 0;
    /// Displayed (picture) height of the decoded frames.
    virtual int height() const = 0;
    /// Nominal frame rate (frames per second; 0 when unknown).
    virtual double frame_rate() const = 0;
    /// True once the stream reported end-of-stream.
    virtual bool eos() const = 0;

    /// Decode the next frame (in stream order). False at EOF / stream error.
    virtual bool read_frame() = 0;
    /// RGBA32 view of the last decoded frame (width*height*4 bytes,
    /// alpha = 255; valid until the next read_frame/seek_zero).
    virtual const std::vector<uint8_t>& rgba() const = 0;
    /// Raw luma plane (width*height bytes) of the last decoded frame when
    /// the backend exposes it; nullptr otherwise. Valid until the next
    /// read_frame/seek_zero. Used by the `_m` alpha companion.
    virtual const std::vector<uint8_t>* luma() const { return nullptr; }

    /// Restart from the beginning (loop playback): re-initializes the demux
    /// and decoder state over the same bytes.
    virtual bool seek_zero() = 0;
};

// ---------------------------------------------------------------------------
// §2 theora decode source.
// ---------------------------------------------------------------------------
class TheoraSource : public VideoSource {
public:
    TheoraSource(const TheoraSource&) = delete;
    TheoraSource& operator=(const TheoraSource&) = delete;
    ~TheoraSource() override;

    /// Open an ogg/theora stream from `bytes` (validates the container and
    /// the theora headers). Returns nullptr when the data carries no
    /// decodable theora stream (callers then treat the channel as
    /// unplayable — the logical immediate-finish fallback).
    static std::unique_ptr<TheoraSource> open(std::vector<uint8_t> bytes);

    /// Displayed (picture) width of the decoded frames.
    int width() const override { return width_; }
    /// Displayed (picture) height of the decoded frames.
    int height() const override { return height_; }
    /// Nominal frame rate (fps_numerator / fps_denominator; 0 when unknown).
    double frame_rate() const override { return frame_rate_; }
    /// True once the stream reported end-of-stream.
    bool eos() const override { return eos_; }

    /// Decode the next frame (in stream order). False at EOF / stream error.
    bool read_frame() override;
    /// RGBA32 view of the last decoded frame (width*height*4 bytes,
    /// alpha = 255; valid until the next read_frame/seek_zero).
    const std::vector<uint8_t>& rgba() const override { return rgba_; }
    /// Retain the raw Y plane so `luma()` exposes it (mask companions only:
    /// the `_m` stream's Y samples ARE the layer alpha).
    void retain_luma(bool on) {
        retain_luma_ = on;
        if (!on) luma_.clear();
    }
    /// Raw luma plane (width*height) of the last decoded frame; nullptr
    /// until the first frame when retention is off.
    const std::vector<uint8_t>* luma() const override {
        return luma_.empty() ? nullptr : &luma_;
    }

    /// Restart from the beginning (loop playback): re-initializes the demux
    /// and decoder state over the same bytes.
    bool seek_zero() override;

private:
    TheoraSource() = default;
    /// Full demux + header/decoder init over bytes_ (open + seek_zero).
    bool init_stream();
    /// Feed input (or drain buffered pages at input end) until a page of the
    /// theora stream is pagein'ed. Returns false when nothing more can be
    /// fed (caller treats that as EOF / failure).
    bool feed_stream_page();

    struct Impl;
    std::unique_ptr<Impl> p_;

    std::vector<uint8_t> bytes_;
    size_t in_pos_ = 0; // read cursor into bytes_
    bool eos_ = false;
    int width_ = 0;  // display (picture) dimensions
    int height_ = 0;
    double frame_rate_ = 0.0;
    std::vector<uint8_t> rgba_;
    bool retain_luma_ = false;
    std::vector<uint8_t> luma_;
};

// ---------------------------------------------------------------------------
// §3 optional ffmpeg decode sources (guard preserved).
// ---------------------------------------------------------------------------
#if defined(OA_HAVE_FFMPEG) && OA_HAVE_FFMPEG

/// container-audio companion of FfmpegSource (movie sound). Opens the SAME bytes through its own demux and decodes the container's best audi...
class FfmpegAudioSource {
public:
    FfmpegAudioSource(const FfmpegAudioSource&) = delete;
    FfmpegAudioSource& operator=(const FfmpegAudioSource&) = delete;
    ~FfmpegAudioSource();

    /// Open a demuxable audio stream from `bytes`. Returns nullptr when the
    /// data carries no decodable audio stream (video-only files, or any
    /// build without FFmpeg: callers then play the movie silently).
    static std::unique_ptr<FfmpegAudioSource> open(std::vector<uint8_t> bytes);

    /// Source sample rate (Hz) of the decoded audio stream.
    long rate() const { return rate_; }
    /// Source channel count of the decoded audio stream.
    int channels() const { return channels_; }
    /// True once the stream reported end-of-stream.
    bool eos() const { return eos_; }

    /// Decode + convert up to `max_frames` frames of INTERLEAVED stereo f32
    /// at 44100 Hz into `interleaved` (room for max_frames*2 floats).
    /// Returns frames written (0 = end of stream / error).
    long read(float* interleaved, long max_frames);

    /// Restart from the beginning (loop playback): tears the demux/decoder
    /// down and re-initializes over the same bytes.
    bool seek_zero();

private:
    FfmpegAudioSource() = default;
    bool init_stream();
    /// Decode one AVFrame and append its converted samples to the window.
    /// False when the decoder is drained or a frame is unsupported.
    bool refill_frame();

    struct Impl;
    std::unique_ptr<Impl> p_;

    std::vector<uint8_t> bytes_;
    bool eos_ = false;
    int rate_ = 0;
    int channels_ = 0;
};

class FfmpegSource : public VideoSource {
public:
    FfmpegSource(const FfmpegSource&) = delete;
    FfmpegSource& operator=(const FfmpegSource&) = delete;
    ~FfmpegSource() override;

    /// Open a demuxable video stream from `bytes` (probes the container,
    /// opens the first video stream's decoder). Returns nullptr when the
    /// data carries no decodable video stream (callers then keep the
    /// logical immediate-finish fallback).
    static std::unique_ptr<FfmpegSource> open(std::vector<uint8_t> bytes);

    /// Displayed (picture) width of the decoded frames.
    int width() const override { return width_; }
    /// Displayed (picture) height of the decoded frames.
    int height() const override { return height_; }
    /// Nominal frame rate (frames per second; 0 when unknown).
    double frame_rate() const override { return frame_rate_; }
    /// True once the stream reported end-of-stream.
    bool eos() const override { return eos_; }

    /// Decode the next frame (in stream order, demuxing on demand). False at
    /// EOF / stream error.
    bool read_frame() override;
    /// RGBA32 view of the last decoded frame (width*height*4 bytes,
    /// alpha = 255; valid until the next read_frame/seek_zero).
    const std::vector<uint8_t>& rgba() const override { return rgba_; }

    /// Restart from the beginning (loop playback): tears the demux/decoder
    /// down and re-initializes over the same bytes.
    bool seek_zero() override;

private:
    FfmpegSource() = default;
    /// Full demux + decoder init over bytes_ (open + seek_zero).
    bool init_stream();

    struct Impl;
    std::unique_ptr<Impl> p_;

    std::vector<uint8_t> bytes_;
    bool eos_ = false;
    int width_ = 0; // display (picture) dimensions
    int height_ = 0;
    double frame_rate_ = 0.0;
    std::vector<uint8_t> rgba_;
};

#endif // OA_HAVE_FFMPEG

} // namespace oa::media
