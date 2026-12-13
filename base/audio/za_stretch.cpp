#include "za_stretch.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kBypassEps = 1e-4;
constexpr int kCompactThreshold = 8192;

inline int16_t clamp_s16(float v) {
    if (v >= 32767.0f)
        return 32767;
    if (v <= -32768.0f)
        return -32768;
    return static_cast<int16_t>(v >= 0.0f ? v + 0.5f : v - 0.5f);
}

} // namespace

ZaStretch::ZaStretch() {
    in_buf_.reserve(16384 * 2);
    out_buf_.reserve(4096 * 2);
    for (int i = 0; i < kOverlap; i++) {
        const double phase = kPi * (static_cast<double>(i) + 0.5) / static_cast<double>(kOverlap);
        fade_in_[i] = static_cast<float>(0.5 - 0.5 * std::cos(phase));
    }
}

void ZaStretch::reset() {
    active_ = false;
    has_tail_ = false;
    last_end_ = 0;
    nominal_pos_ = 0.0;
    in_buf_.clear();
    in_head_ = 0;
    out_buf_.clear();
    out_head_ = 0;
}

void ZaStretch::pull_source(int min_frames, SourceFn source, void *user) {
    const int have = input_frames();
    if (have >= min_frames)
        return;
    const int need = min_frames - have;
    if (in_head_ > 0 && (in_head_ >= kCompactThreshold || in_buf_.size() + static_cast<size_t>(need) * 2 > in_buf_.capacity())) {
        if (have > 0)
            std::memmove(in_buf_.data(), in_buf_.data() + static_cast<size_t>(in_head_) * 2,
                         static_cast<size_t>(have) * 4);
        in_buf_.resize(static_cast<size_t>(have) * 2);
        in_head_ = 0;
    }
    const size_t old_size = in_buf_.size();
    in_buf_.resize(old_size + static_cast<size_t>(need) * 2);
    source(user, in_buf_.data() + old_size, need);
}

void ZaStretch::drop_input(int frames) {
    if (frames <= 0)
        return;
    const int have = input_frames();
    const int actual = std::min(frames, have);
    if (actual == have) {
        in_buf_.clear();
        in_head_ = 0;
    } else {
        in_head_ += actual;
        if (in_head_ >= kCompactThreshold) {
            const int remain = input_frames();
            std::memmove(in_buf_.data(), in_buf_.data() + static_cast<size_t>(in_head_) * 2,
                         static_cast<size_t>(remain) * 4);
            in_buf_.resize(static_cast<size_t>(remain) * 2);
            in_head_ = 0;
        }
    }
    last_end_ -= actual;
    nominal_pos_ -= static_cast<double>(actual);
}

int ZaStretch::find_best_offset(int lo, int hi, int nominal) const {
    if (lo >= hi)
        return lo;

    float ref_mono[kOverlap];
    float ref_energy_full = 0.0f;
    float ref_energy_coarse = 0.0f;
    for (int i = 0; i < kOverlap; i++) {
        const float m = static_cast<float>(tail_[i * 2]) + static_cast<float>(tail_[i * 2 + 1]);
        ref_mono[i] = m;
        const float sq = m * m;
        ref_energy_full += sq;
        if ((i & 3) == 0)
            ref_energy_coarse += sq;
    }

    const int clamped_nom = std::clamp(nominal, lo, hi);
    if (ref_energy_full < 1.0f)
        return clamped_nom;

    /* Stage 1: coarse normalized correlation (stride 4 in both lag and sample). */
    int best_coarse = clamped_nom;
    float best_score = -2.0f;
    const float inv_seek = 1.0f / static_cast<float>(std::max(kSeekHalf, 1));
    for (int c = lo; c <= hi; c += 4) {
        const int16_t *p = in_ptr(c);
        float dot = 0.0f;
        float energy = 0.0f;
        for (int i = 0; i < kOverlap; i += 4) {
            const float s = static_cast<float>(p[i * 2]) + static_cast<float>(p[i * 2 + 1]);
            dot += ref_mono[i] * s;
            energy += s * s;
        }
        const float penalty = 1e-5f * static_cast<float>(std::abs(c - clamped_nom)) * inv_seek;
        const float score = (2.0f * dot) / (ref_energy_coarse + energy + 1.0f) - penalty;
        if (score > best_score) {
            best_score = score;
            best_coarse = c;
        }
    }

    /* Stage 2: exact single-sample refinement around the coarse peak. */
    const int fine_lo = std::max(lo, best_coarse - 4);
    const int fine_hi = std::min(hi, best_coarse + 4);
    int best = best_coarse;
    best_score = -2.0f;
    for (int c = fine_lo; c <= fine_hi; c++) {
        const int16_t *p = in_ptr(c);
        float dot = 0.0f;
        float energy = 0.0f;
        for (int i = 0; i < kOverlap; i++) {
            const float s = static_cast<float>(p[i * 2]) + static_cast<float>(p[i * 2 + 1]);
            dot += ref_mono[i] * s;
            energy += s * s;
        }
        const float penalty = 1e-5f * static_cast<float>(std::abs(c - clamped_nom)) * inv_seek;
        const float score = (2.0f * dot) / (ref_energy_full + energy + 1.0f) - penalty;
        if (score > best_score) {
            best_score = score;
            best = c;
        }
    }
    return best;
}

void ZaStretch::emit_grain(double speed_scale, SourceFn source, void *user, bool drop_prefix) {
    if (out_head_ > 0 && out_head_ >= kCompactThreshold) {
        const int remain = output_frames();
        if (remain > 0)
            std::memmove(out_buf_.data(), out_buf_.data() + static_cast<size_t>(out_head_) * 2,
                         static_cast<size_t>(remain) * 4);
        out_buf_.resize(static_cast<size_t>(remain) * 2);
        out_head_ = 0;
    }

    if (!has_tail_) {
        pull_source(kWindow, source, user);
        const size_t at = out_buf_.size();
        out_buf_.resize(at + static_cast<size_t>(kOutputStep) * 2);
        std::memcpy(out_buf_.data() + at, in_ptr(0), static_cast<size_t>(kOutputStep) * 4);
        std::memcpy(tail_, in_ptr(kOutputStep), static_cast<size_t>(kOverlap) * 4);
        last_end_ = kOutputStep;
        nominal_pos_ = static_cast<double>(kOutputStep) * speed_scale;
        has_tail_ = true;
    } else {
        const int nom = static_cast<int>(std::floor(nominal_pos_ + 0.5));
        const int lo = std::max(0, nom - kSeekHalf);
        const int hi = std::max(lo, nom + kSeekHalf);
        pull_source(hi + kWindow, source, user);

        const int best = find_best_offset(lo, hi, nom);
        const size_t at = out_buf_.size();
        out_buf_.resize(at + static_cast<size_t>(kOutputStep) * 2);
        int16_t *dst = out_buf_.data() + at;
        const int16_t *src = in_ptr(best);

        for (int i = 0; i < kOverlap; i++) {
            const float w_in = fade_in_[i];
            const float w_out = 1.0f - w_in;
            dst[i * 2] = clamp_s16(static_cast<float>(tail_[i * 2]) * w_out + static_cast<float>(src[i * 2]) * w_in);
            dst[i * 2 + 1] =
                clamp_s16(static_cast<float>(tail_[i * 2 + 1]) * w_out + static_cast<float>(src[i * 2 + 1]) * w_in);
        }
        std::memcpy(dst + static_cast<size_t>(kOverlap) * 2, src + static_cast<size_t>(kOverlap) * 2,
                    static_cast<size_t>(kOutputStep - kOverlap) * 4);
        std::memcpy(tail_, in_ptr(best + kOutputStep), static_cast<size_t>(kOverlap) * 4);
        last_end_ = best + kOutputStep;
        nominal_pos_ += static_cast<double>(kOutputStep) * speed_scale;
    }

    if (drop_prefix) {
        const int drop = std::max(0, static_cast<int>(std::floor(nominal_pos_)) - kSeekHalf);
        if (drop > 0)
            drop_input(drop);
    }
}

void ZaStretch::render(int16_t *out, int out_frames, double speed_scale, SourceFn source, void *user) {
    if (out_frames <= 0)
        return;
    speed_scale = std::clamp(speed_scale, 0.25, 4.0);
    const bool bypass = std::fabs(speed_scale - 1.0) < kBypassEps;

    if (bypass && !active_) {
        source(user, out, out_frames);
        return;
    }

    if (bypass) {
        /* Returning to 1.0x: splice smoothly once if the prior grain's tail was already dropped,
         * then drain buffered output and remaining source lookahead before re-entering bypass. */
        if (has_tail_) {
            if (last_end_ < 0 || last_end_ > input_frames())
                emit_grain(1.0, source, user, false);
            if (last_end_ > 0)
                drop_input(last_end_);
            has_tail_ = false;
            nominal_pos_ = 0.0;
        }
        int written = 0;
        const int from_out = std::min(out_frames - written, output_frames());
        if (from_out > 0) {
            std::memcpy(out, out_buf_.data() + static_cast<size_t>(out_head_) * 2, static_cast<size_t>(from_out) * 4);
            out_head_ += from_out;
            written += from_out;
            if (output_frames() == 0) {
                out_buf_.clear();
                out_head_ = 0;
            }
        }
        const int from_in = std::min(out_frames - written, input_frames());
        if (from_in > 0) {
            std::memcpy(out + static_cast<size_t>(written) * 2, in_ptr(0), static_cast<size_t>(from_in) * 4);
            drop_input(from_in);
            written += from_in;
        }
        if (written < out_frames)
            source(user, out + static_cast<size_t>(written) * 2, out_frames - written);
        if (output_frames() == 0 && input_frames() == 0)
            reset();
        return;
    }

    active_ = true;
    while (output_frames() < out_frames)
        emit_grain(speed_scale, source, user);

    std::memcpy(out, out_buf_.data() + static_cast<size_t>(out_head_) * 2, static_cast<size_t>(out_frames) * 4);
    out_head_ += out_frames;
    if (output_frames() == 0) {
        out_buf_.clear();
        out_head_ = 0;
    }
}
