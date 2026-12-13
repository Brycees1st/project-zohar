#pragma once

#include <cstdint>
#include <vector>

/*
 * Pitch-preserving stereo time-stretcher (WSOLA: Waveform Similarity Overlap-Add) for 48 kHz
 * 16-bit stereo PCM. Compresses or expands playback time according to speed_scale (0.25x to 4.0x)
 * without altering pitch, with zero-latency exact bypass at 1.0x and click-free transitions.
 */
class ZaStretch {
  public:
    static constexpr int kOverlap = 384;                    /* 8 ms crossfade at 48 kHz */
    static constexpr int kWindow = 1440;                    /* 30 ms analysis window at 48 kHz */
    static constexpr int kOutputStep = kWindow - kOverlap;  /* 22 ms output grain step */
    static constexpr int kSeekHalf = 336;                   /* +-7 ms (14 ms total, down to ~71 Hz) */

    using SourceFn = void (*)(void *user, int16_t *dst, int frames);

    ZaStretch();

    /* Discards all buffered state so the next render starts fresh. */
    void reset();

    /* True while internal overlap/FIFO state is active (non-bypass). */
    bool active() const { return active_; }

    /* Produces exactly out_frames stereo int16 frames at speed_scale (clamped to [0.25, 4.0]),
     * pulling raw source frames on demand from source(user, dst, n). At speed_scale == 1.0 and
     * once any prior overlap tail has drained, pulls directly into out with zero latency. */
    void render(int16_t *out, int out_frames, double speed_scale, SourceFn source, void *user);

  private:
    void pull_source(int min_frames, SourceFn source, void *user);
    void drop_input(int frames);
    void emit_grain(double speed_scale, SourceFn source, void *user, bool drop_prefix = true);
    int find_best_offset(int lo, int hi, int nominal) const;
    int input_frames() const { return static_cast<int>(in_buf_.size() / 2) - in_head_; }
    int output_frames() const { return static_cast<int>(out_buf_.size() / 2) - out_head_; }
    const int16_t *in_ptr(int frame) const { return in_buf_.data() + static_cast<size_t>(in_head_ + frame) * 2; }

    bool active_ = false;
    bool has_tail_ = false;
    int last_end_ = 0;      /* frame index in input FIFO right after the previous grain */
    double nominal_pos_ = 0.0;

    std::vector<int16_t> in_buf_;
    int in_head_ = 0;
    std::vector<int16_t> out_buf_;
    int out_head_ = 0;

    int16_t tail_[kOverlap * 2] = {};
    float fade_in_[kOverlap] = {};
};
