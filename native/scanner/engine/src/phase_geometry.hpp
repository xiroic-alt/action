#pragma once
#include <array>
#include <cstddef>
#include <vector>
#include <cmath>
#include <algorithm>
#include <cstdint>
#include <opencv2/core.hpp>

// 基于 OpenCV 相位相关的帧间配准，替代 pintu_32 的几何位姿输出。
// 对相邻帧的 80x144 灰度纹理做 Hann 窗相位相关，得到亚像素位移；
// 角度/缩放通过局部梯度结构做保守估计（不使用任何模型）。
namespace pen::pc {
struct PhasePose {
    float dx = 0.f;
    float dy = 0.f;
    float angle_degrees = 0.f;
    float scale_delta = 0.f;
    float x2 = 0.f, y2 = 0.f, x3 = 0.f, y3 = 0.f;
    float bug_logit = 0.f;
};

class PhaseTracker {
    cv::Mat prev_;
    bool havePrev_ = false;
    int count_ = 0;

    static double refineBandDx(const cv::Mat &a, const cv::Mat &b, double initial,
                               int y0, int y1) {
        const int W = a.cols;
        const auto *ap = a.ptr<std::uint8_t>(0);
        const auto *bp = b.ptr<std::uint8_t>(0);
        double dx = initial;
        for (int iteration = 0; iteration < 6; ++iteration) {
            double numerator = 0.0, denominator = 0.0;
            unsigned used = 0;
            for (int y = y0; y < y1; y += 2) {
                const int row = y * W;
                for (int x = 5; x < W - 5; x += 2) {
                    const double q = x + dx;
                    if (q < 2.0 || q > W - 3.0) continue;
                    const int ix = int(std::floor(q));
                    const double alpha = q - ix;
                    const double left = bp[row + ix];
                    const double right = bp[row + ix + 1];
                    const double current = left * (1.0 - alpha) + right * alpha;
                    const double gradient = (double(bp[row + ix + 1]) - bp[row + ix - 1]) * 0.5;
                    const double residual = current - double(ap[row + x]);
                    const double weight = std::fabs(residual) <= 48.0 ? 1.0 : 48.0 / std::fabs(residual);
                    numerator += weight * gradient * residual;
                    denominator += weight * gradient * gradient;
                    ++used;
                }
            }
            if (used < 120 || denominator < 1e-6) break;
            const double step = std::max(-1.0, std::min(1.0, -numerator / denominator));
            dx += step;
            if (std::fabs(step) < 0.002) break;
        }
        return dx;
    }

    static double bandNcc(const cv::Mat &a, const cv::Mat &b, int dx, int y0, int y1) {
        const int W = a.cols;
        const auto *ap = a.ptr<std::uint8_t>(0);
        const auto *bp = b.ptr<std::uint8_t>(0);
        double sa = 0.0, sb = 0.0, saa = 0.0, sbb = 0.0, sab = 0.0;
        unsigned n = 0;
        for (int y = y0; y < y1; y += 2) {
            const int row = y * W;
            for (int x = 7; x < W - 7; x += 2) {
                const int xx = x + dx;
                if (xx < 3 || xx >= W - 3) continue;
                const int i = row + x, j = row + xx;
                const double va = 4.0 * ap[i] - ap[i - 1] - ap[i + 1] - ap[i - W] - ap[i + W];
                const double vb = 4.0 * bp[j] - bp[j - 1] - bp[j + 1] - bp[j - W] - bp[j + W];
                sa += va; sb += vb; saa += va * va; sbb += vb * vb; sab += va * vb; ++n;
            }
        }
        if (n < 80) return -2.0;
        const double va = saa - sa * sa / n, vb = sbb - sb * sb / n;
        if (va < 2000.0 || vb < 2000.0) return -2.0;
        return (sab - sa * sb / n) / std::sqrt(va * vb);
    }

  public:
    void reset() { prev_.release(); havePrev_ = false; count_ = 0; }

    // Multi-band normalized cross-correlation on a text patch (80x144 or
    // higher resolution, e.g. 160x288). The returned dx is expressed in the
    // 80x144 model units expected by WindowGeometry.
    PhasePose track(const cv::Mat &gray) {
        PhasePose p;
        if (gray.empty() || gray.type() != CV_8UC1 || gray.cols < 80 || gray.rows < 144) return p;
        if (!havePrev_ || prev_.size() != gray.size()) {
            gray.copyTo(prev_);
            havePrev_ = true;
            return p;
        }
        const int W = gray.cols, H = gray.rows;
        // Six horizontal strips spanning the text height. Each strip votes for
        // one common x displacement; outliers are rejected by the median vote.
        std::array<int, 6> bandY0{}, bandY1{};
        const int span = (H - 16) / 6;
        for (int b = 0; b < 6; ++b) {
            bandY0[b] = 8 + b * span;
            bandY1[b] = bandY0[b] + span;
        }
        const int R = std::max(4, W / 5); // 80 -> 16, 160 -> 32
        std::array<double, 6> shifts{};
        std::array<double, 6> peaks{};
        unsigned used = 0;
        for (int band = 0; band < 6; ++band) {
            std::vector<double> score(2 * R + 1, -2.0);
            double best = -2.0;
            int bestDx = 0;
            for (int dx = -R; dx <= R; ++dx) {
                score[dx + R] = bandNcc(prev_, gray, dx, bandY0[band], bandY1[band]);
                if (score[dx + R] > best) { best = score[dx + R]; bestDx = dx; }
            }
            const double side = (bestDx >= -R + 2 && bestDx <= R - 2)
                ? std::max(score[bestDx + R - 2], score[bestDx + R + 2]) : best;
            if (best < 0.16 || best - side < 0.006 || std::abs(bestDx) >= R - 1) continue;
            double sub = 0.0;
            if (bestDx > -R && bestDx < R) {
                const double l = score[bestDx + R - 1], c = score[bestDx + R], r = score[bestDx + R + 1];
                const double denom = l - 2.0 * c + r;
                if (std::fabs(denom) > 1e-9) sub = std::max(-0.5, std::min(0.5, 0.5 * (l - r) / denom));
            }
            shifts[used] = refineBandDx(prev_, gray, bestDx + sub, bandY0[band], bandY1[band]);
            peaks[used] = best;
            ++used;
        }
        // Advance the reference even when this frame is rejected, otherwise the
        // next comparison would use a stale page position.
        gray.copyTo(prev_);
        if (used < 3) return p;
        std::sort(shifts.begin(), shifts.begin() + used);
        const double median = shifts[used / 2];
        unsigned consistent = 0;
        for (unsigned i = 0; i < used; ++i)
            if (std::fabs(shifts[i] - median) <= 0.75) ++consistent;
        if (consistent < 3) return p;
        // Convert image-pixel displacement to 80x144 model units and invert
        // the sign (WindowGeometry dx is canvas progression, not image shift).
        p.dx = float(-median * (80.0 / double(W)));
        p.dy = 0.f; // Keep horizontal text baselines from accumulating vertical noise.
        p.angle_degrees = 0.f;
        p.scale_delta = 0.f;
        ++count_;
        return p;
    }
};
} // namespace pen::pc
