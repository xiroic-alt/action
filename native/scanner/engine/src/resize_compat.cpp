#if defined(__ARM_NEON) && !defined(__aarch64__)
#include <arm_neon.h>
#endif
#include "bounded.hpp"
#include "internal.hpp"
#include <algorithm>
#include <cmath>
#include <stdexcept>
namespace pen::stream {
// Re-expressed scalar arithmetic of OpenCV 3.4.3 Carotene's 8UC1 bilinear
// path: vertical first, seven-bit weights truncated, round at BOTH stages.
// Source: opencv/opencv 3.4.3 3rdparty/carotene/src/resize.cpp. See NOTICE.
// Explicit arithmetic also makes host tests independent of the host's SIMD.
template<bool Tone>
void resizeCameraImpl(const cv::Mat &src, cv::Mat &dst, int width, int height,const std::uint8_t *lookup) {
    if (src.type() != CV_8UC1 || width < 1 || height < 1 || width > 1024 || height > 1024)
        throw std::invalid_argument("resize_contract");
    dst.create(height, width, CV_8UC1);
    const float sx = float(src.cols) / width, sy = float(src.rows) / height, ox = .5f * sx - .5f,
                oy = .5f * sy - .5f;
    std::array<int, 1024> left, right, wx;
    for (int x = 0; x < width; ++x) {
        float q = float(x) * sx + ox;
        int hi = int(std::ceil(q));
        wx[x] = int((float(hi) - q) * 128);
        left[x] = bounded(hi - 1, 0, src.cols - 1);
        right[x] = bounded(hi, 0, src.cols - 1);
    }
    for (int y = 0; y < height; ++y) {
        float q = float(y) * sy + oy;
        int lo = int(std::floor(q)), wy = int((float(lo + 1) - q) * 128);
        auto *a = src.ptr<std::uint8_t>(bounded(lo, 0, src.rows - 1));
        auto *b = src.ptr<std::uint8_t>(bounded(lo + 1, 0, src.rows - 1));
        auto *out = dst.ptr<std::uint8_t>(y);
        // Native contact: the horizontal pass is either the identity or
        // an exact half-pixel average. Preserve both seven-bit roundings.
        if (!Tone && (width == src.cols || 2 * width == src.cols)) {
            auto at = [&](int x) {
                return (a[x] * wy + b[x] * (128 - wy) + 64) >> 7;
            };
            int x = 0;
#if defined(__ARM_NEON) && !defined(__aarch64__)
            const auto mix = [&](int i) {
                auto sum = vmull_u8(vld1_u8(a + i), vdup_n_u8(wy));
                return vrshrn_n_u16(vmlal_u8(sum, vld1_u8(b + i), vdup_n_u8(128 - wy)), 7);
            };
            if (width == src.cols) {
                for (; x + 8 <= width; x += 8)
                    vst1_u8(out + x, mix(x));
            } else {
                for (; x + 8 <= width; x += 8) {
                    const auto pair = vcombine_u8(mix(x * 2), mix(x * 2 + 8));
                    vst1_u8(out + x, vrshrn_n_u16(vpaddlq_u8(pair), 1));
                }
            }
#endif
            if (width == src.cols) {
                for (; x < width; ++x)
                    out[x] = at(x);
            } else {
                for (; x < width; ++x)
                    out[x] = (at(2 * x) + at(2 * x + 1) + 1) >> 1;
            }
            continue;
        }
        for (int x = 0; x < width; ++x) {
            const int al=Tone?lookup[a[left[x]]]:a[left[x]],bl=Tone?lookup[b[left[x]]]:b[left[x]],
                ar=Tone?lookup[a[right[x]]]:a[right[x]],br=Tone?lookup[b[right[x]]]:b[right[x]];
            int u = (al * wy + bl * (128 - wy) + 64) >> 7,
                v = (ar * wy + br * (128 - wy) + 64) >> 7;
            out[x] = std::uint8_t((u * wx[x] + v * (128 - wx[x]) + 64) >> 7);
        }
    }
}
void resizeCamera(const cv::Mat &src,cv::Mat &dst,int width,int height) {
    resizeCameraImpl<false>(src,dst,width,height,nullptr);
}
void resizeCameraTone(const cv::Mat &src,cv::Mat &dst,int width,int height,const std::uint8_t *lookup) {
    if(!lookup)throw std::invalid_argument("missing_tone_lookup");
    resizeCameraImpl<true>(src,dst,width,height,lookup);
}
} // namespace pen::stream
