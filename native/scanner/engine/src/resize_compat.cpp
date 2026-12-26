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
void resizeCamera(const cv::Mat &src, cv::Mat &dst, int width, int height) {
    if (src.type() != CV_8UC1 || width < 1 || height < 1 || width > 1024 || height > 1024)
        throw std::invalid_argument("resize_contract");
    dst.create(height, width, CV_8UC1);
    // 对于横幅传感器(640x480)进入竖幅模型输入(160x288)，保持等比缩放并在上下补中性灰边，
    // 避免非等比压扁导致几何回归把直线划扫误判成纵向漂移/裁切。
    if (src.cols * height > src.rows * width) {
        // 源更宽：按宽度适配，垂直居中
        const float scale = float(width) / float(src.cols);
        const int sh = std::max(1, int(std::lround(src.rows * scale)));
        const int y0 = (height - sh) / 2;
        cv::Mat fitted;
        if (sh == height) {
            fitted = src;
        } else {
            cv::Mat tmp(sh, src.cols, src.type());
            for (int y = 0; y < sh; ++y) {
                float q = (float(y) + .5f) * src.rows / sh - .5f;
                int lo = int(std::floor(q)), hi = lo + 1;
                float wy = q - lo;
                auto *a = src.ptr<std::uint8_t>(bounded(lo, 0, src.rows - 1));
                auto *b = src.ptr<std::uint8_t>(bounded(hi, 0, src.rows - 1));
                auto *o = tmp.ptr<std::uint8_t>(y);
                for (int x = 0; x < src.cols; ++x)
                    o[x] = std::uint8_t((a[x] * (1.f - wy) + b[x] * wy + .5f));
            }
            fitted = tmp;
        }
        dst.setTo(180);
        if (y0 >= 0 && y0 + sh <= height) {
            cv::Mat roi = dst(cv::Rect(0, y0, width, sh));
            // 水平直接用 bilinear 缩放到 width
            const float sx = float(fitted.cols) / width, ox = .5f * sx - .5f;
            std::array<int, 1024> left, right, wx;
            for (int x = 0; x < width; ++x) {
                float q = float(x) * sx + ox;
                int hi = int(std::ceil(q));
                wx[x] = int((float(hi) - q) * 128);
                left[x] = bounded(hi - 1, 0, fitted.cols - 1);
                right[x] = bounded(hi, 0, fitted.cols - 1);
            }
            for (int y = 0; y < sh; ++y) {
                auto *in = fitted.ptr<std::uint8_t>(y);
                auto *out = roi.ptr<std::uint8_t>(y);
                for (int x = 0; x < width; ++x)
                    out[x] = std::uint8_t((in[left[x]] * wx[x] + in[right[x]] * (128 - wx[x]) + 64) >> 7);
            }
        }
        return;
    }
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
        for (int x = 0; x < width; ++x) {
            int u = (a[left[x]] * wy + b[left[x]] * (128 - wy) + 64) >> 7,
                v = (a[right[x]] * wy + b[right[x]] * (128 - wy) + 64) >> 7;
            out[x] = std::uint8_t((u * wx[x] + v * (128 - wx[x]) + 64) >> 7);
        }
    }
}
} // namespace pen::stream
