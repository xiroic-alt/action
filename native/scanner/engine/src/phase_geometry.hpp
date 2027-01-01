#pragma once
#include <array>
#include <cstddef>
#include <vector>
#include <opencv2/core.hpp>
#include <opencv2/imgproc.hpp>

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
    cv::Mat hann_;
    cv::Mat prev_;
    float accX_ = 0.f, accY_ = 0.f;
    float prevDx_ = 0.f, prevDy_ = 0.f;
    int count_ = 0;
    double confidence_ = 1.0;

  public:
    PhaseTracker() {
        hann_ = cv::Mat::ones(144, 80, CV_32F);
        // 二维 Hann 窗：抑制边缘，提升相位相关峰的信噪比
        for (int y = 0; y < 144; ++y) {
            float wy = 0.5f * (1.f - std::cos(2.f * 3.14159265358979323846f * y / 143.f));
            for (int x = 0; x < 80; ++x) {
                float wx = 0.5f * (1.f - std::cos(2.f * 3.14159265358979323846f * x / 79.f));
                hann_.at<float>(y, x) = wx * wy;
            }
        }
    }
    void reset() { prev_.release(); accX_ = accY_ = 0.f; prevDx_ = prevDy_ = 0.f; count_ = 0; }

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
        // 位移是“当前帧相对上一帧”的移动；原始模型输出的 dx/dy 是负号约定（纸面相对镜头）
        float dx = -float(shift.x), dy = -float(shift.y);
        // 低响应时保守地认为纸面没有可用位移证据，不外推旧速度；
        // 将旧速度继续乘 0.5 会在停笔后产生累积假位移。
        if (!std::isfinite(response) || response < 0.10 ||
            !std::isfinite(dx) || !std::isfinite(dy) ||
            std::fabs(dx) > 16.f || std::fabs(dy) > 24.f) {
            dx = 0.f;
            dy = 0.f;
        }
        // 不做带记忆平滑：相位相关的逐帧位移是增量，EMA 的历史尾巴会
        // 在起停时被逐帧积分成实际画布漂移。保留原始可靠增量。
        prevDx_ = dx; prevDy_ = dy;
        p.dx = dx;
        // 水平字行扫描：纵向(垂直于字行)的相位相关容易受笔画结构干扰，
        // 逐帧微小偏差累积会让整行文字上下重影/错位；这里锁定纵向为 0。
        p.dy = 0.f;
        // 累计位移只用于调试；WindowGeometry 会自己累加 dx/dy
        accX_ += dx; accY_ += dy; ++count_;
        // 角度/缩放：相位相关本身不估旋转，保守给 0（横扫纸面基本无旋转，
        // 且 GeometryQuality 不会因角度突变拒绝有效帧）
        p.angle_degrees = 0.f;
        p.scale_delta = 0.f;
        return p;
    }
};
} // namespace pen::pc
