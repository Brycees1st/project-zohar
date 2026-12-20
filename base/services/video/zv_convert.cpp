/* Shared YUV-to-RGBA conversion and classic FMV post-processing (zv_convert.h):
 *   - Original bit-exact nearest chroma path when all filters are off.
 *   - Optional block-boundary deblocking in YUV space (8x8/4x4 light, 8x8+16x16 + flat-gradient
 *     debanding strong), strictly mean-preserving and respecting pure black thresholds.
 *   - Optional luma-guided bilateral chroma smoothing respecting MPEG-2 left-cosited and MPEG-1
 *     centered chroma siting, preserving sharp luminance outlines without color bleed. */
#include "zv_convert.h"

#include "zohar/zlog.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <mutex>

namespace {

std::atomic<int> g_chroma_smoothing{0};
std::atomic<int> g_deblocking{ZV_DEBLOCK_OFF};

inline uint8_t clamp8(int v) {
    return static_cast<uint8_t>(v < 0 ? 0 : v > 255 ? 255 : v);
}

inline uint8_t round_clamp8(float v) {
    const float clamped = v < 0.0f ? 0.0f : (v > 255.0f ? 255.0f : v);
    return static_cast<uint8_t>(static_cast<int>(clamped + 0.5f));
}

inline int clamp_idx(int v, int hi) {
    return v < 0 ? 0 : v > hi ? hi : v;
}

/* The coefficients of a matrix from YUV to RGB in units of 1/65536: brightness scale, red from
 * Cr, green from Cb and Cr, blue from Cb. */
struct Matrix {
    int luma, r_cr, g_cb, g_cr, b_cb;
    bool full_range;
};

const Matrix kStudio601 = {76309, 104597, 25675, 53279, 132201, false};
const Matrix kFull601 = {65536, 91881, 22554, 46802, 116130, true};
const Matrix kStudio709 = {76309, 117489, 13954, 34903, 138438, false};
const Matrix kFull709 = {65536, 103206, 12276, 30679, 121609, true};

const Matrix &select_matrix(bool hd, bool full_range) {
    return hd ? (full_range ? kFull709 : kStudio709) : (full_range ? kFull601 : kStudio601);
}

/* Exact original bit-for-bit nearest-chroma conversion path. */
template <typename T, bool FullRange>
void convert_nearest_impl(int width, int height, const uint8_t *y_bytes, int y_stride, const uint8_t *u_bytes,
                          int u_stride, const uint8_t *v_bytes, int v_stride, int shift_x, int shift_y, int shift,
                          const Matrix &k, std::vector<uint8_t> &out) {
    out.resize(static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
    [[maybe_unused]] const int k_luma = k.luma;
    const int k_r_cr = k.r_cr, k_g_cb = k.g_cb, k_g_cr = k.g_cr, k_b_cb = k.b_cb;
    if (shift_x == 1) {
        const int pairs = width >> 1;
        const bool has_tail = (width & 1) != 0;
        for (int y = 0; y < height; y++) {
            const T *row_y = reinterpret_cast<const T *>(y_bytes + static_cast<ptrdiff_t>(y) * y_stride);
            const T *row_u = reinterpret_cast<const T *>(u_bytes + static_cast<ptrdiff_t>(y >> shift_y) * u_stride);
            const T *row_v = reinterpret_cast<const T *>(v_bytes + static_cast<ptrdiff_t>(y >> shift_y) * v_stride);
            uint8_t *dst = &out[static_cast<size_t>(y) * static_cast<size_t>(width) * 4];
            for (int cx = 0; cx < pairs; cx++) {
                const int luma0 = row_y[cx * 2] >> shift;
                const int luma1 = row_y[cx * 2 + 1] >> shift;
                const int cb = (row_u[cx] >> shift) - 128;
                const int cr = (row_v[cx] >> shift) - 128;
                if constexpr (FullRange) {
                    const int r_off = (k_r_cr * cr + 32768) >> 16;
                    const int g_off = (k_g_cb * cb + k_g_cr * cr + 32768) >> 16;
                    const int b_off = (k_b_cb * cb + 32768) >> 16;
                    dst[0] = clamp8(luma0 + r_off);
                    dst[1] = clamp8(luma0 - g_off);
                    dst[2] = clamp8(luma0 + b_off);
                    dst[3] = 128;
                    dst[4] = clamp8(luma1 + r_off);
                    dst[5] = clamp8(luma1 - g_off);
                    dst[6] = clamp8(luma1 + b_off);
                    dst[7] = 128;
                } else {
                    const int r_off = k_r_cr * cr + 32768;
                    const int g_off = -k_g_cb * cb - k_g_cr * cr + 32768;
                    const int b_off = k_b_cb * cb + 32768;
                    const int c0 = k_luma * (luma0 - 16);
                    const int c1 = k_luma * (luma1 - 16);
                    dst[0] = clamp8((c0 + r_off) >> 16);
                    dst[1] = clamp8((c0 + g_off) >> 16);
                    dst[2] = clamp8((c0 + b_off) >> 16);
                    dst[3] = 128;
                    dst[4] = clamp8((c1 + r_off) >> 16);
                    dst[5] = clamp8((c1 + g_off) >> 16);
                    dst[6] = clamp8((c1 + b_off) >> 16);
                    dst[7] = 128;
                }
                dst += 8;
            }
            if (has_tail) {
                const int luma = row_y[width - 1] >> shift;
                const int cb = (row_u[pairs] >> shift) - 128;
                const int cr = (row_v[pairs] >> shift) - 128;
                if constexpr (FullRange) {
                    dst[0] = clamp8(luma + ((k_r_cr * cr + 32768) >> 16));
                    dst[1] = clamp8(luma - ((k_g_cb * cb + k_g_cr * cr + 32768) >> 16));
                    dst[2] = clamp8(luma + ((k_b_cb * cb + 32768) >> 16));
                } else {
                    const int c = k_luma * (luma - 16);
                    dst[0] = clamp8((c + k_r_cr * cr + 32768) >> 16);
                    dst[1] = clamp8((c - k_g_cb * cb - k_g_cr * cr + 32768) >> 16);
                    dst[2] = clamp8((c + k_b_cb * cb + 32768) >> 16);
                }
                dst[3] = 128;
            }
        }
        return;
    }
    for (int y = 0; y < height; y++) {
        const T *row_y = reinterpret_cast<const T *>(y_bytes + static_cast<ptrdiff_t>(y) * y_stride);
        const T *row_u = reinterpret_cast<const T *>(u_bytes + static_cast<ptrdiff_t>(y >> shift_y) * u_stride);
        const T *row_v = reinterpret_cast<const T *>(v_bytes + static_cast<ptrdiff_t>(y >> shift_y) * v_stride);
        uint8_t *dst = &out[static_cast<size_t>(y) * static_cast<size_t>(width) * 4];
        for (int x = 0; x < width; x++) {
            const int luma = row_y[x] >> shift;
            const int cb = (row_u[x >> shift_x] >> shift) - 128;
            const int cr = (row_v[x >> shift_x] >> shift) - 128;
            if constexpr (FullRange) {
                dst[0] = clamp8(luma + ((k_r_cr * cr + 32768) >> 16));
                dst[1] = clamp8(luma - ((k_g_cb * cb + k_g_cr * cr + 32768) >> 16));
                dst[2] = clamp8(luma + ((k_b_cb * cb + 32768) >> 16));
            } else {
                const int c = k_luma * (luma - 16);
                dst[0] = clamp8((c + k_r_cr * cr + 32768) >> 16);
                dst[1] = clamp8((c - k_g_cb * cb - k_g_cr * cr + 32768) >> 16);
                dst[2] = clamp8((c + k_b_cb * cb + 32768) >> 16);
            }
            dst[3] = 128;
            dst += 4;
        }
    }
}

template <typename T>
void convert_nearest(int width, int height, const uint8_t *y_bytes, int y_stride, const uint8_t *u_bytes, int u_stride,
                     const uint8_t *v_bytes, int v_stride, int shift_x, int shift_y, int shift, const Matrix &k,
                     std::vector<uint8_t> &out) {
    if (k.full_range)
        convert_nearest_impl<T, true>(width, height, y_bytes, y_stride, u_bytes, u_stride, v_bytes, v_stride, shift_x,
                                      shift_y, shift, k, out);
    else
        convert_nearest_impl<T, false>(width, height, y_bytes, y_stride, u_bytes, u_stride, v_bytes, v_stride, shift_x,
                                       shift_y, shift, k, out);
}

/* 1D slope-aware block-boundary deblocking across vertical seams x = block, 2*block, ...
 * Only removes the excess step above the local slope (zero distortion on smooth linear gradients),
 * uses true non-overlapping MPEG DCT block boundaries (block >= 8), and stays strictly mean-preserving. */
void deblock_vertical_seams(float *plane, int w, int h, int block, float alpha, float beta, float strength,
                            bool mb_boost) {
    if (block < 8 || w < block + 4)
        return;
    const float s = std::clamp(strength, 0.0f, 1.0f);
    const int mb_stride = block * 2;

    for (int y = 0; y < h; y++) {
        float *row = plane + static_cast<size_t>(y) * static_cast<size_t>(w);
        for (int x = block; x <= w - 4; x += block) {
            const bool is_mb = mb_boost && (x % mb_stride == 0);
            const float a_lim = is_mb ? alpha * 1.15f : alpha;
            const float b_lim = is_mb ? beta * 1.10f : beta;

            const float p3 = row[x - 4];
            const float p2 = row[x - 3];
            const float p1 = row[x - 2];
            const float p0 = row[x - 1];
            const float q0 = row[x + 0];
            const float q1 = row[x + 1];
            const float q2 = row[x + 2];
            const float q3 = row[x + 3];

            const float d = q0 - p0;
            const float ad = std::fabs(d);
            if (ad <= 1.0f || ad >= a_lim)
                continue;
            const float dp1 = p0 - p1;
            const float dq1 = q1 - q0;
            const float gp1 = std::fabs(dp1);
            const float gq1 = std::fabs(dq1);
            if (gp1 >= b_lim || gq1 >= b_lim || ad <= 1.35f * std::max(gp1, gq1) + 0.5f)
                continue;

            const float slope = 0.5f * (dp1 + dq1);
            const float excess = d - slope;
            if (d * excess <= 0.0f)
                continue;
            const float e = d > 0.0f ? std::min(excess, d) : std::max(excess, d);
            if (std::fabs(e) <= 1.0f)
                continue;

            const float gp2 = std::fabs(p1 - p2);
            const float gq2 = std::fabs(q2 - q1);
            const float gp3 = std::fabs(p2 - p3);
            const float gq3 = std::fabs(q3 - q2);
            const float b_flat = b_lim * 0.45f;
            const float b_flat2 = b_lim * 0.60f;

            if (ad < a_lim * 0.78f && gp1 < b_flat && gq1 < b_flat && gp2 < b_flat && gq2 < b_flat &&
                gp3 < b_flat2 && gq3 < b_flat2) {
                /* Symmetric 6-tap flat-region ramp across the seam (zero phase shift, mean-preserving). */
                const float c0 = e * (0.40f * s);
                const float c1 = e * (0.24f * s);
                const float c2 = e * (0.10f * s);
                row[x - 3] = p2 + c2;
                row[x - 2] = p1 + c1;
                row[x - 1] = p0 + c0;
                row[x + 0] = q0 - c0;
                row[x + 1] = q1 - c1;
                row[x + 2] = q2 - c2;
            } else {
                const float clamp0 = a_lim * 0.30f;
                const float c0 = std::clamp(e * (0.30f * s), -clamp0, clamp0);
                row[x - 1] = p0 + c0;
                row[x + 0] = q0 - c0;
                if (gp2 < b_lim && gq2 < b_lim) {
                    const float clamp1 = a_lim * 0.12f;
                    const float c1 = std::clamp(e * (0.10f * s), -clamp1, clamp1);
                    row[x - 2] = p1 + c1;
                    row[x + 1] = q1 - c1;
                }
            }
        }
    }
}

/* 1D slope-aware block-boundary deblocking across horizontal seams y = block, 2*block, ... */
void deblock_horizontal_seams(float *plane, int w, int h, int block, float alpha, float beta, float strength,
                              bool mb_boost) {
    if (block < 8 || h < block + 4)
        return;
    const float s = std::clamp(strength, 0.0f, 1.0f);
    const int mb_stride = block * 2;
    const size_t stride = static_cast<size_t>(w);

    for (int y = block; y <= h - 4; y += block) {
        const bool is_mb = mb_boost && (y % mb_stride == 0);
        const float a_lim = is_mb ? alpha * 1.15f : alpha;
        const float b_lim = is_mb ? beta * 1.10f : beta;
        const float b_flat = b_lim * 0.45f;
        const float b_flat2 = b_lim * 0.60f;
        const float clamp0 = a_lim * 0.30f;
        const float clamp1 = a_lim * 0.12f;

        float *rp3 = plane + static_cast<size_t>(y - 4) * stride;
        float *rp2 = plane + static_cast<size_t>(y - 3) * stride;
        float *rp1 = plane + static_cast<size_t>(y - 2) * stride;
        float *rp0 = plane + static_cast<size_t>(y - 1) * stride;
        float *rq0 = plane + static_cast<size_t>(y + 0) * stride;
        float *rq1 = plane + static_cast<size_t>(y + 1) * stride;
        float *rq2 = plane + static_cast<size_t>(y + 2) * stride;
        float *rq3 = plane + static_cast<size_t>(y + 3) * stride;

        for (int x = 0; x < w; x++) {
            const float p3 = rp3[x];
            const float p2 = rp2[x];
            const float p1 = rp1[x];
            const float p0 = rp0[x];
            const float q0 = rq0[x];
            const float q1 = rq1[x];
            const float q2 = rq2[x];
            const float q3 = rq3[x];

            const float d = q0 - p0;
            const float ad = std::fabs(d);
            if (ad <= 1.0f || ad >= a_lim)
                continue;
            const float dp1 = p0 - p1;
            const float dq1 = q1 - q0;
            const float gp1 = std::fabs(dp1);
            const float gq1 = std::fabs(dq1);
            if (gp1 >= b_lim || gq1 >= b_lim || ad <= 1.35f * std::max(gp1, gq1) + 0.5f)
                continue;

            const float slope = 0.5f * (dp1 + dq1);
            const float excess = d - slope;
            if (d * excess <= 0.0f)
                continue;
            const float e = d > 0.0f ? std::min(excess, d) : std::max(excess, d);
            if (std::fabs(e) <= 1.0f)
                continue;

            const float gp2 = std::fabs(p1 - p2);
            const float gq2 = std::fabs(q2 - q1);
            const float gp3 = std::fabs(p2 - p3);
            const float gq3 = std::fabs(q3 - q2);

            if (ad < a_lim * 0.78f && gp1 < b_flat && gq1 < b_flat && gp2 < b_flat && gq2 < b_flat &&
                gp3 < b_flat2 && gq3 < b_flat2) {
                const float c0 = e * (0.40f * s);
                const float c1 = e * (0.24f * s);
                const float c2 = e * (0.10f * s);
                rp2[x] = p2 + c2;
                rp1[x] = p1 + c1;
                rp0[x] = p0 + c0;
                rq0[x] = q0 - c0;
                rq1[x] = q1 - c1;
                rq2[x] = q2 - c2;
            } else {
                const float c0 = std::clamp(e * (0.30f * s), -clamp0, clamp0);
                rp0[x] = p0 + c0;
                rq0[x] = q0 - c0;
                if (gp2 < b_lim && gq2 < b_lim) {
                    const float c1 = std::clamp(e * (0.10f * s), -clamp1, clamp1);
                    rp1[x] = p1 + c1;
                    rq1[x] = q1 - c1;
                }
            }
        }
    }
}

void deblock_plane(float *plane, int w, int h, int block_x, int block_y, float alpha, float beta, float strength,
                   bool mb_boost) {
    deblock_vertical_seams(plane, w, h, block_x, alpha, beta, strength, mb_boost);
    deblock_horizontal_seams(plane, w, h, block_y, alpha, beta, strength, mb_boost);
}

/* Deterministic interleaved gradient noise (Jimenez 2014) in [0, 1) for non-negative x, y.
 * Uses integer truncation instead of std::floor (exact for all v >= 0 in normal video sizes). */
inline float gradient_noise_pre(float x_term, float y_term) {
    const float v = x_term + y_term;
    const float f = 52.9829189f * (v - static_cast<float>(static_cast<int>(v)));
    return f - static_cast<float>(static_cast<int>(f));
}

/* Precomputed 64-entry quarter-circle sin/cos LUT for fast deband_luma tap offsets. */
struct DebandTrigLut {
    float cos_v[64];
    float sin_v[64];
};

const DebandTrigLut &deband_trig_lut() {
    static DebandTrigLut lut;
    static std::once_flag once;
    std::call_once(once, [] {
        for (int i = 0; i < 64; i++) {
            const float angle = (static_cast<float>(i) + 0.5f) * (1.5707963f / 64.0f);
            lut.cos_v[i] = std::cos(angle);
            lut.sin_v[i] = std::sin(angle);
        }
    });
    return lut;
}

/* Symmetric 4-tap flat-gradient debanding on luma (used in ZV_DEBLOCK_STRONG). Smooths stepped
 * quantization bands in dark fog/walls while skipping true edges and preserving black floor. */
void deband_luma(std::vector<float> &y_plane, std::vector<float> &tmp, int w, int h, bool full_range) {
    if (w < 8 || h < 8)
        return;
    tmp.resize(y_plane.size());
    const float black_guard = full_range ? 3.0f : 19.0f;
    const float max_tap_diff = 5.5f;
    const float max_avg_diff = 3.5f;
    const int max_x = w - 1;
    const int max_y = h - 1;
    const float *src = y_plane.data();
    float *dst = tmp.data();
    const DebandTrigLut &trig = deband_trig_lut();

    for (int y = 0; y < h; y++) {
        const size_t row = static_cast<size_t>(y) * static_cast<size_t>(w);
        const float y_term1 = static_cast<float>(y) * 0.00583715f;
        const float y_term2 = static_cast<float>(y + 31) * 0.00583715f;
        const float y_term3 = static_cast<float>(y + 13) * 0.00583715f;
        for (int x = 0; x < w; x++) {
            const float c = src[row + static_cast<size_t>(x)];
            if (c <= black_guard) {
                dst[row + static_cast<size_t>(x)] = c;
                continue;
            }
            const float n1 = gradient_noise_pre(static_cast<float>(x) * 0.06711056f, y_term1);
            const float n2 = gradient_noise_pre(static_cast<float>(x + 17) * 0.06711056f, y_term2);
            const float r = static_cast<float>(4 + static_cast<int>(n1 * 9.0f)); /* 4..12 pixels */
            const int ti = std::min(static_cast<int>(n2 * 64.0f), 63);
            const int dx = static_cast<int>(trig.cos_v[ti] * r + 0.5f);
            const int dy = static_cast<int>(trig.sin_v[ti] * r + 0.5f);

            const float s0 = src[static_cast<size_t>(clamp_idx(y + dy, max_y)) * static_cast<size_t>(w) +
                                 static_cast<size_t>(clamp_idx(x + dx, max_x))];
            const float s1 = src[static_cast<size_t>(clamp_idx(y - dy, max_y)) * static_cast<size_t>(w) +
                                 static_cast<size_t>(clamp_idx(x - dx, max_x))];
            const float s2 = src[static_cast<size_t>(clamp_idx(y + dx, max_y)) * static_cast<size_t>(w) +
                                 static_cast<size_t>(clamp_idx(x - dy, max_x))];
            const float s3 = src[static_cast<size_t>(clamp_idx(y - dx, max_y)) * static_cast<size_t>(w) +
                                 static_cast<size_t>(clamp_idx(x + dy, max_x))];

            const float dmax = std::max(std::max(std::fabs(s0 - c), std::fabs(s1 - c)),
                                        std::max(std::fabs(s2 - c), std::fabs(s3 - c)));
            if (dmax < max_tap_diff) {
                const float avg = (s0 + s1 + s2 + s3) * 0.25f;
                if (std::fabs(avg - c) < max_avg_diff) {
                    const float dither = gradient_noise_pre(static_cast<float>(x + 47) * 0.06711056f, y_term3) - 0.5f;
                    dst[row + static_cast<size_t>(x)] = std::clamp(avg + dither * 0.7f, 0.0f, 255.0f);
                    continue;
                }
            }
            dst[row + static_cast<size_t>(x)] = c;
        }
    }
    y_plane.swap(tmp);
}

/* Precomputed Gaussian luma-similarity LUT for bilateral chroma smoothing (sigma = 14.0). */
const float *chroma_gauss_lut() {
    static float lut[256];
    static std::once_flag once;
    std::call_once(once, [] {
        const float inv_2s2 = 1.0f / (2.0f * 14.0f * 14.0f);
        for (int i = 0; i < 256; i++) {
            const float d = static_cast<float>(i);
            lut[i] = std::exp(-(d * d) * inv_2s2);
        }
    });
    return lut;
}

template <typename T>
void copy_plane_to_float(const uint8_t *src_bytes, int stride_bytes, int w, int h, int shift, std::vector<float> &dst) {
    dst.resize(static_cast<size_t>(w) * static_cast<size_t>(h));
    const float scale = shift > 0 ? 1.0f / static_cast<float>(1 << shift) : 1.0f;
    for (int y = 0; y < h; y++) {
        const T *row = reinterpret_cast<const T *>(src_bytes + static_cast<ptrdiff_t>(y) * stride_bytes);
        float *out = dst.data() + static_cast<size_t>(y) * static_cast<size_t>(w);
        for (int x = 0; x < w; x++)
            out[x] = static_cast<float>(row[x]) * scale;
    }
}

template <typename T>
void convert_filtered(int width, int height, const uint8_t *y_bytes, int y_stride, const uint8_t *u_bytes, int u_stride,
                      const uint8_t *v_bytes, int v_stride, int shift_x, int shift_y, int shift, const Matrix &k,
                      bool chroma_left, const ZvFilterOptions &opt, zv::ConvertScratch &scratch,
                      std::vector<uint8_t> &out) {
    const int cw = std::max(1, (width + (1 << shift_x) - 1) >> shift_x);
    const int ch = std::max(1, (height + (1 << shift_y) - 1) >> shift_y);

    copy_plane_to_float<T>(y_bytes, y_stride, width, height, shift, scratch.y);
    copy_plane_to_float<T>(u_bytes, u_stride, cw, ch, shift, scratch.u);
    copy_plane_to_float<T>(v_bytes, v_stride, cw, ch, shift, scratch.v);

    /* Stage 1: Block-boundary deblocking in YUV space (before chroma upsampling).
     * MPEG-1/2 DCT blocks are 8x8 in luma AND 8x8 in chroma (one 8x8 U/V block per 16x16 macroblock). */
    if (opt.deblocking == ZV_DEBLOCK_LIGHT) {
        deblock_plane(scratch.y.data(), width, height, 8, 8, 18.0f, 7.0f, 0.70f, false);
        deblock_plane(scratch.u.data(), cw, ch, 8, 8, 14.0f, 5.0f, 0.75f, false);
        deblock_plane(scratch.v.data(), cw, ch, 8, 8, 14.0f, 5.0f, 0.75f, false);
    } else if (opt.deblocking == ZV_DEBLOCK_STRONG) {
        deblock_plane(scratch.y.data(), width, height, 8, 8, 26.0f, 10.0f, 0.95f, true);
        deblock_plane(scratch.u.data(), cw, ch, 8, 8, 20.0f, 8.0f, 0.95f, false);
        deblock_plane(scratch.v.data(), cw, ch, 8, 8, 20.0f, 8.0f, 0.95f, false);
        deband_luma(scratch.y, scratch.tmp, width, height, k.full_range);
    }

    const bool smooth_chroma = opt.chroma_smoothing != 0 && (shift_x > 0 || shift_y > 0);
    if (smooth_chroma) {
        /* Representative luma at each chroma sample location (respecting MPEG-2 left vs MPEG-1 centered). */
        scratch.yc.resize(static_cast<size_t>(cw) * static_cast<size_t>(ch));
        const float *yp = scratch.y.data();
        float *yc = scratch.yc.data();
        for (int cy = 0; cy < ch; cy++) {
            const int y0 = clamp_idx(cy << shift_y, height - 1);
            const int y1 = shift_y ? clamp_idx(y0 + 1, height - 1) : y0;
            const float *ry0 = yp + static_cast<size_t>(y0) * static_cast<size_t>(width);
            const float *ry1 = yp + static_cast<size_t>(y1) * static_cast<size_t>(width);
            float *out_yc = yc + static_cast<size_t>(cy) * static_cast<size_t>(cw);
            for (int cx = 0; cx < cw; cx++) {
                if (shift_x) {
                    const int x0 = clamp_idx(cx << 1, width - 1);
                    if (chroma_left) {
                        const int xm = clamp_idx(x0 - 1, width - 1);
                        const int xp = clamp_idx(x0 + 1, width - 1);
                        const float h0 = 0.25f * ry0[xm] + 0.50f * ry0[x0] + 0.25f * ry0[xp];
                        const float h1 = 0.25f * ry1[xm] + 0.50f * ry1[x0] + 0.25f * ry1[xp];
                        out_yc[cx] = 0.5f * (h0 + h1);
                    } else {
                        const int x1 = clamp_idx(x0 + 1, width - 1);
                        out_yc[cx] = 0.25f * (ry0[x0] + ry0[x1] + ry1[x0] + ry1[x1]);
                    }
                } else {
                    out_yc[cx] = 0.5f * (ry0[cx] + ry1[cx]);
                }
            }
        }
    }

    /* Stage 2: Optional luma-guided bilateral chroma upsampling + YUV-to-RGBA conversion. */
    out.resize(static_cast<size_t>(width) * static_cast<size_t>(height) * 4);
    const float *yp = scratch.y.data();
    const float *up = scratch.u.data();
    const float *vp = scratch.v.data();
    const float *yc = smooth_chroma ? scratch.yc.data() : nullptr;
    const float *glut = smooth_chroma ? chroma_gauss_lut() : nullptr;

    const float k_luma = static_cast<float>(k.luma) / 65536.0f;
    const float k_r_cr = static_cast<float>(k.r_cr) / 65536.0f;
    const float k_g_cb = static_cast<float>(k.g_cb) / 65536.0f;
    const float k_g_cr = static_cast<float>(k.g_cr) / 65536.0f;
    const float k_b_cb = static_cast<float>(k.b_cb) / 65536.0f;
    const bool full_range = k.full_range;
    const int cw_max = cw - 1;

    auto write_rgba = [&](uint8_t *dst, float luma, float u_val, float v_val) {
        const float cb = u_val - 128.0f;
        const float cr = v_val - 128.0f;
        float r, g, b;
        if (full_range) {
            r = luma + k_r_cr * cr;
            g = luma - k_g_cb * cb - k_g_cr * cr;
            b = luma + k_b_cb * cb;
        } else {
            const float c = k_luma * (luma - 16.0f);
            r = c + k_r_cr * cr;
            g = c - k_g_cb * cb - k_g_cr * cr;
            b = c + k_b_cb * cb;
        }
        dst[0] = round_clamp8(r);
        dst[1] = round_clamp8(g);
        dst[2] = round_clamp8(b);
        dst[3] = 128;
    };

    for (int y = 0; y < height; y++) {
        const float *row_y = yp + static_cast<size_t>(y) * static_cast<size_t>(width);
        uint8_t *dst = &out[static_cast<size_t>(y) * static_cast<size_t>(width) * 4];

        if (!smooth_chroma) {
            const int cy0 = clamp_idx(y >> shift_y, ch - 1);
            const float *ru0 = up + static_cast<size_t>(cy0) * static_cast<size_t>(cw);
            const float *rv0 = vp + static_cast<size_t>(cy0) * static_cast<size_t>(cw);
            for (int x = 0; x < width; x++) {
                const int cx = clamp_idx(x >> shift_x, cw_max);
                write_rgba(dst, row_y[x], ru0[cx], rv0[cx]);
                dst += 4;
            }
            continue;
        }

        int cy0 = 0, cy1 = 0;
        float fy0 = 1.0f, fy1 = 0.0f;
        if (shift_y) {
            const float cy_f = (static_cast<float>(y) - 0.5f) * 0.5f;
            const float fl = std::floor(cy_f);
            const int iy0 = static_cast<int>(fl);
            cy0 = clamp_idx(iy0, ch - 1);
            cy1 = clamp_idx(iy0 + 1, ch - 1);
            fy1 = std::clamp(cy_f - fl, 0.0f, 1.0f);
            fy0 = 1.0f - fy1;
        } else {
            cy0 = cy1 = clamp_idx(y, ch - 1);
        }

        const float *ru0 = up + static_cast<size_t>(cy0) * static_cast<size_t>(cw);
        const float *rv0 = vp + static_cast<size_t>(cy0) * static_cast<size_t>(cw);
        const float *ru1 = up + static_cast<size_t>(cy1) * static_cast<size_t>(cw);
        const float *rv1 = vp + static_cast<size_t>(cy1) * static_cast<size_t>(cw);
        const float *ryc0 = yc + static_cast<size_t>(cy0) * static_cast<size_t>(cw);
        const float *ryc1 = yc + static_cast<size_t>(cy1) * static_cast<size_t>(cw);

        auto bilateral_4 = [&](float luma, int cx0, int cx1, float sw00, float sw01, float sw10, float sw11,
                               float &u_val, float &v_val) {
            const float w00 = sw00 * glut[clamp_idx(static_cast<int>(std::fabs(luma - ryc0[cx0]) + 0.5f), 255)];
            const float w01 = sw01 * glut[clamp_idx(static_cast<int>(std::fabs(luma - ryc0[cx1]) + 0.5f), 255)];
            const float w10 = sw10 * glut[clamp_idx(static_cast<int>(std::fabs(luma - ryc1[cx0]) + 0.5f), 255)];
            const float w11 = sw11 * glut[clamp_idx(static_cast<int>(std::fabs(luma - ryc1[cx1]) + 0.5f), 255)];
            const float wsum = w00 + w01 + w10 + w11;
            if (wsum > 1e-4f) {
                const float inv = 1.0f / wsum;
                u_val = (w00 * ru0[cx0] + w01 * ru0[cx1] + w10 * ru1[cx0] + w11 * ru1[cx1]) * inv;
                v_val = (w00 * rv0[cx0] + w01 * rv0[cx1] + w10 * rv1[cx0] + w11 * rv1[cx1]) * inv;
            } else {
                u_val = sw00 * ru0[cx0] + sw01 * ru0[cx1] + sw10 * ru1[cx0] + sw11 * ru1[cx1];
                v_val = sw00 * rv0[cx0] + sw01 * rv0[cx1] + sw10 * rv1[cx0] + sw11 * rv1[cx1];
            }
        };

        auto bilateral_2 = [&](float luma, int cx0, float &u_val, float &v_val) {
            const float w00 = fy0 * glut[clamp_idx(static_cast<int>(std::fabs(luma - ryc0[cx0]) + 0.5f), 255)];
            const float w10 = fy1 * glut[clamp_idx(static_cast<int>(std::fabs(luma - ryc1[cx0]) + 0.5f), 255)];
            const float wsum = w00 + w10;
            if (wsum > 1e-4f) {
                const float inv = 1.0f / wsum;
                u_val = (w00 * ru0[cx0] + w10 * ru1[cx0]) * inv;
                v_val = (w00 * rv0[cx0] + w10 * rv1[cx0]) * inv;
            } else {
                u_val = fy0 * ru0[cx0] + fy1 * ru1[cx0];
                v_val = fy0 * rv0[cx0] + fy1 * rv1[cx0];
            }
        };

        if (shift_x == 1) {
            if (chroma_left) {
                /* MPEG-2 left-cosited: even x sits directly on cx0 (fx0=1, fx1=0); odd x sits midway (0.5, 0.5). */
                const float sw0_half = fy0 * 0.5f;
                const float sw1_half = fy1 * 0.5f;
                const int pairs = width >> 1;
                for (int k_x = 0; k_x < pairs; k_x++) {
                    const int cx0 = k_x < cw_max ? k_x : cw_max;
                    const int cx1 = k_x + 1 < cw_max ? k_x + 1 : cw_max;
                    float u_val, v_val;
                    const float luma0 = row_y[k_x * 2];
                    bilateral_2(luma0, cx0, u_val, v_val);
                    write_rgba(dst, luma0, u_val, v_val);
                    const float luma1 = row_y[k_x * 2 + 1];
                    bilateral_4(luma1, cx0, cx1, sw0_half, sw0_half, sw1_half, sw1_half, u_val, v_val);
                    write_rgba(dst + 4, luma1, u_val, v_val);
                    dst += 8;
                }
                if (width & 1) {
                    const int cx0 = pairs < cw_max ? pairs : cw_max;
                    float u_val, v_val;
                    const float luma0 = row_y[width - 1];
                    bilateral_2(luma0, cx0, u_val, v_val);
                    write_rgba(dst, luma0, u_val, v_val);
                }
            } else {
                /* MPEG-1 centered: x=0 clamps to cx0=0; even x=2k blends (k-1, k) at (0.25, 0.75);
                 * odd x=2k+1 blends (k, k+1) at (0.75, 0.25). */
                const float sw0_q1 = fy0 * 0.25f, sw0_q3 = fy0 * 0.75f;
                const float sw1_q1 = fy1 * 0.25f, sw1_q3 = fy1 * 0.75f;
                {
                    float u_val, v_val;
                    const float luma0 = row_y[0];
                    bilateral_2(luma0, 0, u_val, v_val);
                    write_rgba(dst, luma0, u_val, v_val);
                    dst += 4;
                }
                if (width > 1) {
                    const int cx1 = 1 < cw_max ? 1 : cw_max;
                    float u_val, v_val;
                    const float luma1 = row_y[1];
                    bilateral_4(luma1, 0, cx1, sw0_q3, sw0_q1, sw1_q3, sw1_q1, u_val, v_val);
                    write_rgba(dst, luma1, u_val, v_val);
                    dst += 4;
                }
                const int pairs = width >> 1;
                for (int k_x = 1; k_x < pairs; k_x++) {
                    const int cx_prev = (k_x - 1) < cw_max ? (k_x - 1) : cw_max;
                    const int cx_cur = k_x < cw_max ? k_x : cw_max;
                    const int cx_next = (k_x + 1) < cw_max ? (k_x + 1) : cw_max;
                    float u_val, v_val;
                    const float luma0 = row_y[k_x * 2];
                    bilateral_4(luma0, cx_prev, cx_cur, sw0_q1, sw0_q3, sw1_q1, sw1_q3, u_val, v_val);
                    write_rgba(dst, luma0, u_val, v_val);
                    const float luma1 = row_y[k_x * 2 + 1];
                    bilateral_4(luma1, cx_cur, cx_next, sw0_q3, sw0_q1, sw1_q3, sw1_q1, u_val, v_val);
                    write_rgba(dst + 4, luma1, u_val, v_val);
                    dst += 8;
                }
                if (width > 2 && (width & 1)) {
                    const int cx_prev = (pairs - 1) < cw_max ? (pairs - 1) : cw_max;
                    const int cx_cur = pairs < cw_max ? pairs : cw_max;
                    float u_val, v_val;
                    const float luma0 = row_y[width - 1];
                    bilateral_4(luma0, cx_prev, cx_cur, sw0_q1, sw0_q3, sw1_q1, sw1_q3, u_val, v_val);
                    write_rgba(dst, luma0, u_val, v_val);
                }
            }
        } else {
            for (int x = 0; x < width; x++) {
                const int cx0 = clamp_idx(x, cw_max);
                float u_val, v_val;
                const float luma = row_y[x];
                bilateral_2(luma, cx0, u_val, v_val);
                write_rgba(dst, luma, u_val, v_val);
                dst += 4;
            }
        }
    }
}

ZvFilterOptions active_options(const ZvFilterOptions *given) {
    if (given)
        return *given;
    ZvFilterOptions o = {};
    zv_filter_options(&o);
    return o;
}

} // namespace

void zv_set_filter_options(const ZvFilterOptions *options) {
    if (!options) {
        g_chroma_smoothing.store(0, std::memory_order_relaxed);
        g_deblocking.store(ZV_DEBLOCK_OFF, std::memory_order_relaxed);
        return;
    }
    g_chroma_smoothing.store(options->chroma_smoothing ? 1 : 0, std::memory_order_relaxed);
    g_deblocking.store(std::clamp(options->deblocking, static_cast<int>(ZV_DEBLOCK_OFF),
                                  static_cast<int>(ZV_DEBLOCK_COUNT - 1)),
                       std::memory_order_relaxed);
}

void zv_filter_options(ZvFilterOptions *out) {
    if (!out)
        return;
    out->chroma_smoothing = g_chroma_smoothing.load(std::memory_order_relaxed);
    out->deblocking = g_deblocking.load(std::memory_order_relaxed);
}

namespace zv {

void convert_planes_u8(int width, int height, const uint8_t *y_data, int y_stride, const uint8_t *u_data, int u_stride,
                       const uint8_t *v_data, int v_stride, int shift_x, int shift_y, bool full_range, bool hd,
                       bool chroma_left, const ZvFilterOptions *options, ConvertScratch &scratch,
                       std::vector<uint8_t> &out) {
    if (width <= 0 || height <= 0) {
        out.clear();
        return;
    }
    const ZvFilterOptions opt = active_options(options);
    const Matrix &k = select_matrix(hd, full_range);
    const bool smooth_chroma = opt.chroma_smoothing != 0 && (shift_x > 0 || shift_y > 0);
    if (!smooth_chroma && opt.deblocking == ZV_DEBLOCK_OFF) {
        convert_nearest<uint8_t>(width, height, y_data, y_stride, u_data, u_stride, v_data, v_stride, shift_x, shift_y,
                                 0, k, out);
        return;
    }
    convert_filtered<uint8_t>(width, height, y_data, y_stride, u_data, u_stride, v_data, v_stride, shift_x, shift_y, 0,
                              k, chroma_left, opt, scratch, out);
}

void convert_planes_u16(int width, int height, const uint16_t *y_data, int y_stride_bytes, const uint16_t *u_data,
                        int u_stride_bytes, const uint16_t *v_data, int v_stride_bytes, int shift_x, int shift_y,
                        int shift, bool full_range, bool hd, bool chroma_left, const ZvFilterOptions *options,
                        ConvertScratch &scratch, std::vector<uint8_t> &out) {
    if (width <= 0 || height <= 0) {
        out.clear();
        return;
    }
    const ZvFilterOptions opt = active_options(options);
    const Matrix &k = select_matrix(hd, full_range);
    const uint8_t *yb = reinterpret_cast<const uint8_t *>(y_data);
    const uint8_t *ub = reinterpret_cast<const uint8_t *>(u_data);
    const uint8_t *vb = reinterpret_cast<const uint8_t *>(v_data);
    const bool smooth_chroma = opt.chroma_smoothing != 0 && (shift_x > 0 || shift_y > 0);
    if (!smooth_chroma && opt.deblocking == ZV_DEBLOCK_OFF) {
        convert_nearest<uint16_t>(width, height, yb, y_stride_bytes, ub, u_stride_bytes, vb, v_stride_bytes, shift_x,
                                  shift_y, shift, k, out);
        return;
    }
    convert_filtered<uint16_t>(width, height, yb, y_stride_bytes, ub, u_stride_bytes, vb, v_stride_bytes, shift_x,
                               shift_y, shift, k, chroma_left, opt, scratch, out);
}

#ifdef ZOHAR_HAVE_FFMPEG
int convert_avframe(const AVFrame *f, bool probed_replacement, bool mpeg2_default_left, ConvertScratch &scratch,
                    std::vector<uint8_t> &out) {
    int shift_x = 1, shift_y = 1, bits = 8;
    bool full_range = f->color_range == AVCOL_RANGE_JPEG;
    switch (f->format) {
    case AV_PIX_FMT_YUVJ420P: full_range = true; break;
    case AV_PIX_FMT_YUV420P: break;
    case AV_PIX_FMT_YUV422P: shift_y = 0; break;
    case AV_PIX_FMT_YUV444P: shift_x = shift_y = 0; break;
    case AV_PIX_FMT_YUV420P10LE: bits = 10; break;
    case AV_PIX_FMT_YUV422P10LE: shift_y = 0; bits = 10; break;
    case AV_PIX_FMT_YUV444P10LE: shift_x = shift_y = 0; bits = 10; break;
    default:
        zlog_write(zlog_channel("video"), ZLOG_ERROR, "picture format %d is not handled", f->format);
        return Z_ERROR_UNSUPPORTED;
    }
    /* High-definition pictures of a replacement movie use the HD matrix unless the file names the
     * standard-definition one. */
    const bool hd = probed_replacement && f->height >= 720 && f->colorspace != AVCOL_SPC_BT470BG &&
                    f->colorspace != AVCOL_SPC_SMPTE170M;
    const bool chroma_left = f->chroma_location == AVCHROMA_LOC_LEFT ||
                             (f->chroma_location == AVCHROMA_LOC_UNSPECIFIED && mpeg2_default_left);
    if (bits == 8) {
        convert_planes_u8(f->width, f->height, f->data[0], f->linesize[0], f->data[1], f->linesize[1], f->data[2],
                          f->linesize[2], shift_x, shift_y, full_range, hd, chroma_left, nullptr, scratch, out);
    } else {
        convert_planes_u16(f->width, f->height, reinterpret_cast<const uint16_t *>(f->data[0]), f->linesize[0],
                           reinterpret_cast<const uint16_t *>(f->data[1]), f->linesize[1],
                           reinterpret_cast<const uint16_t *>(f->data[2]), f->linesize[2], shift_x, shift_y, bits - 8,
                           full_range, hd, chroma_left, nullptr, scratch, out);
    }
    return Z_OK;
}
#endif

} // namespace zv
