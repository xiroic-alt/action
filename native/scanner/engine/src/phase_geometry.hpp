#pragma once
#include <array>
#include <cstddef>
#include <vector>
#include <cmath>
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

// 基于 OpenCV 相位相关的帧间配准，替代 pintu_32 的几何位姿输出。
// 对相邻帧 80x144 灰度纹理做 Hann 窗相位相关，得到亚像素位移。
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
    cv::Mat hann_;
    cv::Mat prev_;
    std::array<float, 144> prevProfile_{};
    bool haveProfile_ = false;
    int count_ = 0;

  public:
    PhaseTracker() {
        hann_ = cv::Mat::ones(144, 80, CV_32F);
        for (int y = 0; y < 144; ++y) {
            float wy = 0.5f * (1.f - std::cos(2.f * 3.14159265358979323846f * y / 143.f));
            for (int x = 0; x < 80; ++x) {
                float wx = 0.5f * (1.f - std::cos(2.f * 3.14159265358979323846f * x / 79.f));
                hann_.at<float>(y, x) = wx * wy;
            }
        }
    }
    void reset() { prev_.release(); haveProfile_ = false; count_ = 0; }

    // 输入 80x144 CV_8UC1（与 FramePtr::match() 一致），返回 batch-local 位姿增量
    PhasePose track(const cv::Mat &gray) {
        PhasePose p;
        if (gray.empty() || gray.cols != 80 || gray.rows != 144) return p;
        cv::Mat f;
        gray.convertTo(f, CV_32F, 1.0 / 255.0);
        f -= cv::mean(f);
        cv::Mat win;
        cv::multiply(f, hann_, win);
        if (prev_.empty()) {
            prev_ = win.clone();
            return p;
        }
        double response = 0.0;
        cv::Point2d shift = cv::phaseCorrelate(prev_, win, cv::Mat(), &response);
        prev_ = win.clone();
        float dx = -float(shift.x);
        float pcDy = -float(shift.y);
        if (!std::isfinite(response) || response < 0.10 || !std::isfinite(pcDy) ||
            std::fabs(pcDy) > 24.f)
            pcDy = 0.f;
        // 相位相关对亚像素位移敏感；低响应/异常值时保守归零，避免噪声累积。
        if (!std::isfinite(response) || response < 0.10 ||
            !std::isfinite(dx) || std::fabs(dx) > 16.f) {
            dx = 0.f;
        }
        // 纵向位移改用行投影一维相关：把每行墨迹量作为信号，对上下移动更稳健，
        // 避免二维相位相关在横向文字上把 dy 噪声当成真实移动而堆叠。
        std::array<float, 144> profile{};
        for (int y = 0; y < 144; ++y) {
            const auto *row = gray.ptr<std::uint8_t>(y);
            float sum = 0.f;
            for (int x = 0; x < 80; ++x) sum += std::max(0, 160 - int(row[x]));
            profile[y] = sum;
        }
        float dy = 0.f;
        if (haveProfile_) {
            double bestScore = -2.0, secondScore = -2.0;
            int bestShift = 0;
            for (int d = -24; d <= 24; ++d) {
                double sa = 0, sb = 0, saa = 0, sbb = 0, sab = 0;
                unsigned n = 0;
                for (int y = std::max(0, -d); y < std::min(144, 144 - d); ++y) {
                    const double a = prevProfile_[y], b = profile[y + d];
                    sa += a; sb += b; saa += a * a; sbb += b * b; sab += a * b; ++n;
                }
                if (n < 40) continue;
                const double va = saa - sa * sa / n, vb = sbb - sb * sb / n;
                if (va < 1.0 || vb < 1.0) continue;
                const double score = (sab - sa * sb / n) / std::sqrt(va * vb);
                if (score > bestScore) { secondScore = bestScore; bestScore = score; bestShift = d; }
                else if (score > secondScore) secondScore = score;
            }
            if (bestScore > 0.35 && bestScore - secondScore > 0.01 && std::abs(bestShift) < 24)
                dy = -float(bestShift);
        }
        prevProfile_ = profile;
        haveProfile_ = true;
        // 纵向死区：小于 1 行的抖动归零，避免单行扫描上下漂移。
        if (std::fabs(dy) < 1.0f) dy = 0.f;
        // 双路校验：二维相位相关的 dy 与行投影 dy 必须同号且接近才采用。
        // 横向文字的相位相关 dy 噪声大，两路通常不一致 → 归零；
        // 纯图形/真实换行时两路一致 → 采用，支持纵向拼接。
        if (std::fabs(pcDy) < 0.5f || std::fabs(dy) < 1.0f ||
            (pcDy > 0) != (dy > 0) || std::fabs(pcDy - dy) > 1.5f)
            dy = 0.f;
        else
            dy = 0.5f * (pcDy + dy);
        p.dx = dx;
        p.dy = dy;
        p.angle_degrees = 0.f;
        p.scale_delta = 0.f;
        ++count_;
        return p;
    }
};
} // namespace pen::pc
