#include "internal.hpp"
#include <opencv2/imgproc.hpp>
#include <chrono>
#include <iostream>
#include <limits>
#include <stdexcept>
using namespace pen::stream;
static void need(bool ok, const char *message) { if (!ok) throw std::runtime_error(message); }
static cv::Mat paper(int width = 80) {
    cv::Mat p(144, width, CV_8UC1, cv::Scalar(212));
    cv::RNG rng(9);
    for (int x = 0; x < width; x += 80) {
        cv::rectangle(p, cv::Rect(x + 8, 8, 62, 125), cv::Scalar(38), 2);
        for (int y = 30; y < 130; y += 24)
            cv::putText(p, std::to_string(rng.uniform(100, 999)), cv::Point(x + 12, y),
                        cv::FONT_HERSHEY_SIMPLEX, .45, cv::Scalar(20), 1, cv::LINE_AA);
    }
    return p;
}
static cv::Matx33d turn(double degrees, double x = 0, double y = 0) {
    auto a = cv::getRotationMatrix2D(cv::Point2f(40, 72), degrees, 1);
    cv::Matx33d h = cv::Matx33d::eye();
    for (int i = 0; i < 2; ++i) for (int j = 0; j < 3; ++j) h(i, j) = a.at<double>(i, j);
    h(0, 2) += x; h(1, 2) += y; return h;
}
static double error(const cv::Matx33d &a, const cv::Matx33d &b) {
    double worst = 0;
    for (double y : {20., 70., 120.}) for (double x : {15., 40., 65.}) {
        auto p = a * cv::Vec3d(x, y, 1), q = b * cv::Vec3d(x, y, 1);
        worst = std::max(worst, std::hypot(p[0] / p[2] - q[0] / q[2], p[1] / p[2] - q[1] / q[2]));
    }
    return worst;
}
int main() {
    try {
        auto budget = std::make_shared<Budget>(Limits{}); Pages scratch;
        const auto reference = paper();
        for (double angle : {-3., 0., 3.}) {
            const auto truth = turn(angle, 5, -3), prior = turn(2, 2, -1) * truth;
            cv::Mat current;
            cv::warpPerspective(reference, current, truth, reference.size(), cv::INTER_LINEAR | cv::WARP_INVERSE_MAP,
                                cv::BORDER_CONSTANT, cv::Scalar(212));
            cv::RNG rng(71);
            for (int y = 0; y < current.rows; ++y) for (int x = 0; x < current.cols; ++x)
                current.at<std::uint8_t>(y, x) = std::uint8_t(.85 * current.at<std::uint8_t>(y, x) + 12 + rng.uniform(-3, 4));
            cv::Matx33d aligned;
            need(refineImageTransform(current.data, reference.data, prior, aligned, budget, scratch), "small image-supported correction accepted");
            const auto e = error(aligned, truth);
            std::cout << "REFINEMENT angle=" << angle << " original_error=" << error(prior, truth) << " aligned_error=" << e << '\n';
            need(e < 1, "correction agrees with independent ground-truth geometry");
        }
        cv::Mat blank(144, 80, CV_8UC1, cv::Scalar(210)), unrelated(144, 80, CV_8UC1);
        cv::RNG rng(14); rng.fill(unrelated, cv::RNG::UNIFORM, 0, 256);
        cv::Matx33d aligned;
        need(!refineImageTransform(blank.data, blank.data, turn(0, 3, 2), aligned, budget, scratch), "no invented alignment without texture");
        need(!refineImageTransform(unrelated.data, reference.data, turn(0), aligned, budget, scratch), "unrelated images rejected");
        need(!refineImageTransform(reference.data, reference.data, turn(35), aligned, budget, scratch), "wrong turning tail not repaired through the safety gate");
        cv::Mat grid(144, 80, CV_8UC1, cv::Scalar(210));
        for (int x = 0; x < 80; x += 8) cv::line(grid, cv::Point(x, 0), cv::Point(x, 143), cv::Scalar(25));
        for (int y = 0; y < 144; y += 8) cv::line(grid, cv::Point(0, y), cv::Point(79, y), cv::Scalar(25));
        need(!refineImageTransform(grid.data, grid.data, turn(0, 2, 0), aligned, budget, scratch), "ambiguous repeated grid is not snapped to an arbitrary cell");
        auto invalid = turn(0); invalid(0, 0) = std::numeric_limits<double>::quiet_NaN();
        need(!refineImageTransform(reference.data, reference.data, invalid, aligned, budget, scratch), "nonfinite prior rejected");
        scratch.clear(); need(!budget->other, "standalone scratch released");
        {
            GeometryQuality guard; bool changed = false;
            need(!guard.accept(cv::Matx33d::eye(), reference.data, budget), "valid initial image");
            guard.rememberModel(cv::Matx33d::eye());
            const cv::Matx33d reflected(-1, 0, 160, 0, 1, 0, 0, 0, 1);
            const auto candidate = guard.refine(reflected, reference.data, budget, changed);
            need(!changed && guard.accept(candidate, reference.data, budget), "invalid model transform cannot be rescued");
            guard.clear();
        }
        const auto scene = paper(240);
        const cv::Matx33d up(2, 0, .5, 0, 2, .5, 0, 0, 1), down = up.inv();
        GeometryQuality quality; unsigned changed = 0;
        for (unsigned i = 0; i < 12; ++i) {
            auto current = scene(cv::Rect(3 * i, 0, 80, 144)).clone();
            const cv::Matx33d truth(1, 0, 3 * i, 0, 1, 0, 0, 0, 1);
            const auto original = up * truth * turn(i ? (i % 2 ? 1.5 : -1.5) : 0, i ? 1 : 0, i ? -1 : 0) * down;
            bool refined = false;
            const auto work = quality.refine(original, current.data, budget, refined);
            need(!quality.accept(work, current.data, budget), "refined stream remains inside unchanged safety checks");
            quality.rememberModel(original); changed += refined;
            need(error(down * work * up, truth) < 1.5, "relative model motion does not accumulate prior corrections twice");
        }
        need(changed >= 6, "stream actually used image evidence");
        quality.finish(); quality.clear(); need(!budget->other, "history and workspaces released");
        std::cout << "IMAGE_REFINEMENT_GROUND_TRUTH_BOUNDS_AND_LIFETIME_OK\n"; return 0;
    } catch (const std::exception &e) { std::cerr << e.what() << '\n'; return 1; }
}
