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
    void reset() { prev_.release(); count_ = 0; }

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
        float dy = -float(shift.y);
        // 相位相关对亚像素位移敏感；低响应/异常值时保守归零，避免噪声累积。
        if (!std::isfinite(response) || response < 0.10 ||
            !std::isfinite(dx) || std::fabs(dx) > 16.f) {
            dx = 0.f;
        }
        // 纵向：允许跨行扫描。小幅噪声（<0.4 匹配像素，约 1.3 原始像素）
        // 归零以避免单行扫描时上下漂移；真实跨行移动远大于该阈值。
        if (!std::isfinite(response) || response < 0.10 ||
            !std::isfinite(dy) || std::fabs(dy) > 24.f) {
            dy = 0.f;
        }
        if (std::fabs(dy) < 0.40f) dy = 0.f;
        p.dx = dx;
        p.dy = dy;
        p.angle_degrees = 0.f;
        p.scale_delta = 0.f;
        ++count_;
        return p;
    }
};
} // namespace pen::pc
