/* Tests of the classic FMV post-processing filters (chroma smoothing and block-boundary deblocking). */
#include "ztest.h"

#include "zohar/zv.h"
#include "zv_convert.h"

#include <cmath>
#include <cstdint>
#include <vector>

namespace {

double mean_channel(const std::vector<uint8_t> &rgba, int ch) {
    double sum = 0.0;
    const size_t n = rgba.size() / 4;
    for (size_t i = 0; i < n; i++)
        sum += rgba[i * 4 + static_cast<size_t>(ch)];
    return sum / static_cast<double>(n);
}

/* Global option defaults, clamping, and null reset. */
int test_options_api() {
    ZvFilterOptions o = {99, 99};
    zv_set_filter_options(nullptr);
    zv_filter_options(&o);
    ZTEST_CHECK_EQ(o.chroma_smoothing, 0);
    ZTEST_CHECK_EQ(o.deblocking, ZV_DEBLOCK_OFF);

    ZvFilterOptions set = {1, ZV_DEBLOCK_STRONG};
    zv_set_filter_options(&set);
    zv_filter_options(&o);
    ZTEST_CHECK_EQ(o.chroma_smoothing, 1);
    ZTEST_CHECK_EQ(o.deblocking, ZV_DEBLOCK_STRONG);

    ZvFilterOptions clamped = {5, 999};
    zv_set_filter_options(&clamped);
    zv_filter_options(&o);
    ZTEST_CHECK_EQ(o.chroma_smoothing, 1);
    ZTEST_CHECK_EQ(o.deblocking, ZV_DEBLOCK_STRONG);

    zv_set_filter_options(nullptr);
    return 0;
}

/* Chroma smoothing interpolates smooth 4:2:0 color gradients while preventing bleed across sharp
 * luma edges, and preserves overall brightness. */
int test_chroma_smoothing() {
    const int w = 32, h = 32, cw = w / 2, ch = h / 2;
    std::vector<uint8_t> y(static_cast<size_t>(w * h), 120);
    std::vector<uint8_t> u(static_cast<size_t>(cw * ch), 128);
    std::vector<uint8_t> v(static_cast<size_t>(cw * ch), 128);

    /* Smooth horizontal Cr ramp across the image. */
    for (int cy = 0; cy < ch; cy++)
        for (int cx = 0; cx < cw; cx++)
            v[static_cast<size_t>(cy * cw + cx)] = static_cast<uint8_t>(96 + cx * 4);

    zv::ConvertScratch scratch;
    std::vector<uint8_t> off_rgba, on_rgba;
    ZvFilterOptions opt_off = {0, ZV_DEBLOCK_OFF};
    ZvFilterOptions opt_on = {1, ZV_DEBLOCK_OFF};
    zv::convert_planes_u8(w, h, y.data(), w, u.data(), cw, v.data(), cw, 1, 1, false, false, false, &opt_off, scratch,
                          off_rgba);
    zv::convert_planes_u8(w, h, y.data(), w, u.data(), cw, v.data(), cw, 1, 1, false, false, false, &opt_on, scratch,
                          on_rgba);

    /* Off mode repeats each 2x2 chroma cell identically (x=2k and x=2k+1 match). */
    const int row = 16;
    ZTEST_CHECK_EQ(off_rgba[static_cast<size_t>((row * w + 8) * 4)],
                   off_rgba[static_cast<size_t>((row * w + 9) * 4)]);
    /* On mode smoothly interpolates between neighboring cells (x=9 lies between x=8 and x=10). */
    const int r8 = on_rgba[static_cast<size_t>((row * w + 8) * 4)];
    const int r9 = on_rgba[static_cast<size_t>((row * w + 9) * 4)];
    const int r10 = on_rgba[static_cast<size_t>((row * w + 10) * 4)];
    ZTEST_CHECK(r8 < r9 && r9 < r10);
    /* Alpha stays 128 everywhere. */
    for (size_t i = 3; i < on_rgba.size(); i += 4)
        ZTEST_CHECK_EQ(on_rgba[i], 128);

    /* Sharp luma + chroma edge: bright red left half (x < 16), dark neutral right half (x >= 16). */
    for (int py = 0; py < h; py++) {
        for (int px = 0; px < w; px++)
            y[static_cast<size_t>(py * w + px)] = px < 16 ? 160 : 32;
    }
    for (int cy = 0; cy < ch; cy++) {
        for (int cx = 0; cx < cw; cx++) {
            u[static_cast<size_t>(cy * cw + cx)] = cx < 8 ? 90 : 128;
            v[static_cast<size_t>(cy * cw + cx)] = cx < 8 ? 220 : 128;
        }
    }
    zv::convert_planes_u8(w, h, y.data(), w, u.data(), cw, v.data(), cw, 1, 1, false, false, false, &opt_off, scratch,
                          off_rgba);
    zv::convert_planes_u8(w, h, y.data(), w, u.data(), cw, v.data(), cw, 1, 1, false, false, false, &opt_on, scratch,
                          on_rgba);

    /* Just across the edge at x=16 (dark neutral side), red must not bleed strongly from the red side. */
    const uint8_t *p16 = &on_rgba[static_cast<size_t>((row * w + 16) * 4)];
    ZTEST_CHECK(std::abs(static_cast<int>(p16[0]) - static_cast<int>(p16[2])) <= 3);
    /* Mean brightness is preserved (no darkening). */
    ZTEST_CHECK(std::fabs(mean_channel(on_rgba, 0) - mean_channel(off_rgba, 0)) < 1.5);
    ZTEST_CHECK(std::fabs(mean_channel(on_rgba, 1) - mean_channel(off_rgba, 1)) < 1.5);
    /* Top row (y = 0) and left column (x = 0) on centered 4:2:0 must clamp to chroma sample 0,
     * not blend in sample 1. */
    std::fill(y.begin(), y.end(), 120);
    std::fill(u.begin(), u.end(), 128);
    std::fill(v.begin(), v.end(), 128);
    for (int cy = 0; cy < ch; cy++)
        for (int cx = 0; cx < cw; cx++)
            v[static_cast<size_t>(cy * cw + cx)] = (cx == 0 && cy == 0) ? 200 : 80;
    zv::convert_planes_u8(w, h, y.data(), w, u.data(), cw, v.data(), cw, 1, 1, false, false, false, &opt_off, scratch,
                          off_rgba);
    zv::convert_planes_u8(w, h, y.data(), w, u.data(), cw, v.data(), cw, 1, 1, false, false, false, &opt_on, scratch,
                          on_rgba);
    ZTEST_CHECK(std::abs(static_cast<int>(on_rgba[0]) - static_cast<int>(off_rgba[0])) <= 1);
    return 0;
}

/* Deblocking smooths 8x8/16x16 block seams without blurring sharp true edges or shifting brightness. */
int test_deblocking() {
    const int w = 64, h = 64, cw = w / 2, ch = h / 2;
    std::vector<uint8_t> y(static_cast<size_t>(w * h));
    std::vector<uint8_t> u(static_cast<size_t>(cw * ch), 128);
    std::vector<uint8_t> v(static_cast<size_t>(cw * ch), 128);

    /* Left half (x < 32): alternating 8x8 blocks with small 8-level compression steps.
     * Right half (x >= 32): sharp true edge at x = 48 (40 vs 200). */
    for (int py = 0; py < h; py++) {
        for (int px = 0; px < w; px++) {
            if (px < 32) {
                const int bx = px / 8;
                y[static_cast<size_t>(py * w + px)] = (bx & 1) ? 108 : 100;
            } else {
                y[static_cast<size_t>(py * w + px)] = px < 48 ? 40 : 200;
            }
        }
    }

    zv::ConvertScratch scratch;
    std::vector<uint8_t> off_rgba, light_rgba, strong_rgba;
    ZvFilterOptions opt_off = {0, ZV_DEBLOCK_OFF};
    ZvFilterOptions opt_light = {0, ZV_DEBLOCK_LIGHT};
    ZvFilterOptions opt_strong = {0, ZV_DEBLOCK_STRONG};
    zv::convert_planes_u8(w, h, y.data(), w, u.data(), cw, v.data(), cw, 1, 1, false, false, true, &opt_off, scratch,
                          off_rgba);
    zv::convert_planes_u8(w, h, y.data(), w, u.data(), cw, v.data(), cw, 1, 1, false, false, true, &opt_light, scratch,
                          light_rgba);
    zv::convert_planes_u8(w, h, y.data(), w, u.data(), cw, v.data(), cw, 1, 1, false, false, true, &opt_strong, scratch,
                          strong_rgba);

    const int row = 20;
    auto seam_diff = [&](const std::vector<uint8_t> &img, int x) {
        return std::abs(static_cast<int>(img[static_cast<size_t>((row * w + x) * 4)]) -
                        static_cast<int>(img[static_cast<size_t>((row * w + x - 1) * 4)]));
    };

    /* 8x8 block seam at x=8 is noticeably reduced by both light and strong deblocking. */
    const int block_off = seam_diff(off_rgba, 8);
    const int block_light = seam_diff(light_rgba, 8);
    const int block_strong = seam_diff(strong_rgba, 8);
    ZTEST_CHECK(block_off >= 8);
    ZTEST_CHECK(block_light < block_off);
    ZTEST_CHECK(block_strong <= block_light);

    /* Sharp true edge at x=48 is completely preserved (not blurred). */
    ZTEST_CHECK_EQ(seam_diff(light_rgba, 48), seam_diff(off_rgba, 48));
    ZTEST_CHECK_EQ(seam_diff(strong_rgba, 48), seam_diff(off_rgba, 48));

    /* Pure black floor stays pure black (important for IPU dark-pixel alpha thresholds). */
    std::fill(y.begin(), y.end(), 16);
    zv::convert_planes_u8(w, h, y.data(), w, u.data(), cw, v.data(), cw, 1, 1, false, false, true, &opt_strong, scratch,
                          strong_rgba);
    ZTEST_CHECK_EQ(strong_rgba[0], 0);
    ZTEST_CHECK_EQ(strong_rgba[1], 0);
    ZTEST_CHECK_EQ(strong_rgba[2], 0);

    /* Mean brightness is preserved (no darkening). */
    ZTEST_CHECK(std::fabs(mean_channel(light_rgba, 1) - mean_channel(off_rgba, 1)) < 1.0);

    /* Smooth linear gradient in both luma and chroma: deblocking must NOT invent false 8x8 blocks. */
    for (int py = 0; py < h; py++)
        for (int px = 0; px < w; px++)
            y[static_cast<size_t>(py * w + px)] = static_cast<uint8_t>(24 + px * 2 + py);
    for (int cy = 0; cy < ch; cy++)
        for (int cx = 0; cx < cw; cx++) {
            u[static_cast<size_t>(cy * cw + cx)] = static_cast<uint8_t>(96 + cx * 2);
            v[static_cast<size_t>(cy * cw + cx)] = static_cast<uint8_t>(160 - cy * 2);
        }
    zv::convert_planes_u8(w, h, y.data(), w, u.data(), cw, v.data(), cw, 1, 1, false, false, true, &opt_off, scratch,
                          off_rgba);
    zv::convert_planes_u8(w, h, y.data(), w, u.data(), cw, v.data(), cw, 1, 1, false, false, true, &opt_light, scratch,
                          light_rgba);
    zv::convert_planes_u8(w, h, y.data(), w, u.data(), cw, v.data(), cw, 1, 1, false, false, true, &opt_strong, scratch,
                          strong_rgba);
    for (size_t i = 0; i < off_rgba.size(); i++) {
        ZTEST_CHECK(std::abs(static_cast<int>(light_rgba[i]) - static_cast<int>(off_rgba[i])) <= 1);
        ZTEST_CHECK(std::abs(static_cast<int>(strong_rgba[i]) - static_cast<int>(off_rgba[i])) <= 1);
    }
    return 0;
}

/* 10-bit conversion path matches 8-bit when shifted cleanly. */
int test_10bit_filtered() {
    const int w = 16, h = 16, cw = 8, ch = 8;
    std::vector<uint8_t> y8(static_cast<size_t>(w * h), 120);
    std::vector<uint8_t> u8(static_cast<size_t>(cw * ch), 110);
    std::vector<uint8_t> v8(static_cast<size_t>(cw * ch), 150);
    std::vector<uint16_t> y10(static_cast<size_t>(w * h), 120 << 2);
    std::vector<uint16_t> u10(static_cast<size_t>(cw * ch), 110 << 2);
    std::vector<uint16_t> v10(static_cast<size_t>(cw * ch), 150 << 2);

    zv::ConvertScratch scratch;
    std::vector<uint8_t> rgba8, rgba10;
    ZvFilterOptions opt = {1, ZV_DEBLOCK_LIGHT};
    zv::convert_planes_u8(w, h, y8.data(), w, u8.data(), cw, v8.data(), cw, 1, 1, false, true, true, &opt, scratch,
                          rgba8);
    zv::convert_planes_u16(w, h, y10.data(), w * 2, u10.data(), cw * 2, v10.data(), cw * 2, 1, 1, 2, false, true, true,
                           &opt, scratch, rgba10);
    ZTEST_CHECK(rgba8 == rgba10);
    return 0;
}

} // namespace

int main() {
    if (test_options_api() != 0)
        return 1;
    if (test_chroma_smoothing() != 0)
        return 1;
    if (test_deblocking() != 0)
        return 1;
    if (test_10bit_filtered() != 0)
        return 1;
    return 0;
}
