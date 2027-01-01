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
    float prevDx_ = 0.f;
    int count_ = 0;

    static double refineBandDx(const cv::Mat &a, const cv::Mat &b, double initial,
                               int y0, int y1) {
        const auto *ap = a.ptr<std::uint8_t>(0);
        const auto *bp = b.ptr<std::uint8_t>(0);
        double dx = initial;
        for (int iteration = 0; iteration < 6; ++iteration) {
            double numerator = 0.0, denominator = 0.0;
            unsigned used = 0;
            for (int y = y0; y < y1; y += 2) {
                const int row = y * 80;
                for (int x = 5; x < 75; x += 2) {
                    const double q = x + dx;
                    if (q < 2.0 || q > 77.0) continue;
                    const int ix = int(std::floor(q));
                    const double alpha = q - ix;
                    const double left = bp[row + ix];
                    const double right = bp[row + ix + 1];
                    const double current = left * (1.0 - alpha) + right * alpha;
                    const double gradient = (double(bp[row + ix + 1]) - bp[row + ix - 1]) * 0.5;
                    const double residual = current - double(ap[row + x]);
                    // Huber weight prevents saturated/specular pixels dominating.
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
        const auto *ap = a.ptr<std::uint8_t>(0);
        const auto *bp = b.ptr<std::uint8_t>(0);
        double sa = 0.0, sb = 0.0, saa = 0.0, sbb = 0.0, sab = 0.0;
        unsigned n = 0;
        for (int y = y0; y < y1; y += 2) {
            const int row = y * 80;
            for (int x = 7; x < 73; x += 2) {
                const int xx = x + dx;
                if (xx < 3 || xx >= 77) continue;
                // High-pass samples reduce sensitivity to slow illumination ramps.
                const int i = row + x, j = row + xx;
                const double va = 4.0 * ap[i] - ap[i - 1] - ap[i + 1] - ap[i - 80] - ap[i + 80];
                const double vb = 4.0 * bp[j] - bp[j - 1] - bp[j + 1] - bp[j - 80] - bp[j + 80];
                sa += va; sb += vb; saa += va * va; sbb += vb * vb; sab += va * vb; ++n;
            }
        }
        if (n < 80) return -2.0;
        const double va = saa - sa * sa / n, vb = sbb - sb * sb / n;
        if (va < 2000.0 || vb < 2000.0) return -2.0;
        return (sab - sa * sb / n) / std::sqrt(va * vb);
    }

  public:
    void reset() { prev_.release(); havePrev_ = false; prevDx_ = 0.f; count_ = 0; }

    // Multi-band normalized cross-correlation on 80x144 text patches.
    // Independent horizontal strips vote for one common x shift. This is more
    // robust than a whole-frame phase peak when the image contains repeated
    // strokes, blank margins, or vertically varying print density.
    PhasePose track(const cv::Mat &gray) {
        PhasePose p;
        if (gray.empty() || gray.cols != 80 || gray.rows != 144 || gray.type() != CV_8UC1) return p;
        if (!havePrev_) {
            gray.copyTo(prev_);
            havePrev_ = true;
            return p;
        }
        static constexpr int bands[][2] = {{8,32},{32,56},{56,80},{80,104},{104,128},{112,136}};
        std::array<double, 6> shifts{};
        std::array<double, 6> peaks{};
        unsigned used = 0;
        for (unsigned band = 0; band < 6; ++band) {
            std::array<double, 33> score{};
            double best = -2.0;
            int bestDx = 0;
            for (int dx = -16; dx <= 16; ++dx) {
                score[dx + 16] = bandNcc(prev_, gray, dx, bands[band][0], bands[band][1]);
                if (score[dx + 16] > best) { best = score[dx + 16]; bestDx = dx; }
            }
            const double side = bestDx >= -14 && bestDx <= 14
                ? std::max(score[bestDx + 16 - 2], score[bestDx + 16 + 2]) : best;
            // Reject weak/flat strips, but allow a smooth fractional peak.
            if (best < 0.16 || best - side < 0.006 || std::abs(bestDx) >= 15) continue;
            double sub = 0.0;
            if (bestDx > -16 && bestDx < 16) {
                const double l = score[bestDx + 15], c = score[bestDx + 16], r = score[bestDx + 17];
                const double denom = l - 2.0 * c + r;
                if (std::fabs(denom) > 1e-9) sub = std::max(-0.5, std::min(0.5, 0.5 * (l - r) / denom));
            }
            shifts[used] = refineBandDx(prev_, gray, bestDx + sub,
                                        bands[band][0], bands[band][1]);
            peaks[used] = best;
            ++used;
        }
        // Advance reference even on a rejected frame to avoid matching against
        // a stale page position after the pen has moved.
        gray.copyTo(prev_);
        if (used < 3) return p;
        std::sort(shifts.begin(), shifts.begin() + used);
        const double median = shifts[used / 2];
        unsigned consistent = 0;
        for (unsigned i = 0; i < used; ++i)
            if (std::fabs(shifts[i] - median) <= 0.75) ++consistent;
        if (consistent < 3) return p;
        // Current patch has shifted opposite the page advance. WindowGeometry's
        // dx convention is the inverse (positive canvas progression).
        p.dx = float(-median);
        p.dy = 0.f; // Keep horizontal text baselines from accumulating vertical noise.
        p.angle_degrees = 0.f;
        p.scale_delta = 0.f;
        prevDx_ = p.dx;
        ++count_;
        return p;
    }
};
} // namespace pen::pc
