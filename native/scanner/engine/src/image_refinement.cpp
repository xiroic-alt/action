#include "internal.hpp"
#include <algorithm>
#include <cmath>
#include <opencv2/imgproc.hpp>

namespace pen::stream {
namespace {
constexpr int Width = 80, Height = 144, Samples = 25 * 46;
struct Sample { double x, y, fixed, moving, gx, gy; };
double pixel(const std::uint8_t *p, double x, double y) {
    const int ix = int(x), iy = int(y);
    const double ax = x - ix, ay = y - iy;
    return (p[iy * Width + ix] * (1 - ax) + p[iy * Width + ix + 1] * ax) * (1 - ay) +
           (p[(iy + 1) * Width + ix] * (1 - ax) + p[(iy + 1) * Width + ix + 1] * ax) * ay;
}
bool point(const cv::Matx33d &h, double x, double y, double &u, double &v) {
    const auto p = h * cv::Vec3d(x, y, 1);
    if (!std::isfinite(p[2]) || std::abs(p[2]) < 1e-8) return false;
    u = p[0] / p[2]; v = p[1] / p[2];
    return std::isfinite(u) && std::isfinite(v);
}
bool smallCorrection(const cv::Matx33d &before, const cv::Matx33d &after) {
    for (double y : {0., 72., 143.}) for (double x : {0., 40., 79.}) {
        double u, v, a, b;
        if (!point(before, x, y, u, v) || !point(after, x, y, a, b) ||
            std::hypot(u - a, v - b) > 12) return false;
    }
    auto q = after * before.inv();
    if (std::abs(q(2, 2)) < 1e-8) return false;
    q *= 1 / q(2, 2);
    const double det = q(0, 0) * q(1, 1) - q(0, 1) * q(1, 0);
    const double sum = q(0, 0) * q(0, 0) + q(0, 1) * q(0, 1) +
                       q(1, 0) * q(1, 0) + q(1, 1) * q(1, 1);
    const double hi = std::sqrt((sum + std::sqrt(std::max(0., sum * sum - 4 * det * det))) / 2);
    return std::isfinite(det) && det > 0 && hi <= 1.25 && det / hi >= .8;
}
double imageScore(const std::uint8_t *current, const std::uint8_t *reference, const cv::Matx33d &h) {
    double si = 0, sj = 0, ii = 0, jj = 0, ij = 0;
    unsigned count = 0;
    for (int y = 3; y < 141; y += 3) for (int x = 3; x < 77; x += 3) {
        double u, v;
        if (!point(h, x, y, u, v) || u < 2 || u >= 77 || v < 2 || v >= 141) continue;
        const double i = current[y * Width + x], j = pixel(reference, u, v);
        si += i; sj += j; ii += i * i; jj += j * j; ij += i * j; ++count;
    }
    if (count < 160) return -2;
    const double vi = ii - si * si / count, vj = jj - sj * sj / count;
    if (vi < 50 * count || vj < 50 * count) return -2;
    return (ij - si * sj / count) / std::sqrt(vi * vj);
}
}

bool refineImageTransform(const std::uint8_t *current, const std::uint8_t *reference,
                          const cv::Matx33d &prior, cv::Matx33d &refined,
                          const std::shared_ptr<Budget> &budget, Pages &scratch) {
    if (!current || !reference) return false;
    for (double x : prior.val) if (!std::isfinite(x)) return false;
    const std::size_t pixels = Width * Height;
    const auto bytes = 2 * pixels + Samples * sizeof(Sample);
    if (scratch.size() < bytes) { scratch.clear(); scratch.allocate(bytes, budget, budget->other); }
    auto *a = scratch.bytes(), *b = a + pixels;
    auto *samples = reinterpret_cast<Sample *>(b + pixels);
    cv::GaussianBlur(cv::Mat(Height, Width, CV_8UC1, const_cast<std::uint8_t *>(reference)),
                     cv::Mat(Height, Width, CV_8UC1, a), cv::Size(5, 5), 0);
    cv::GaussianBlur(cv::Mat(Height, Width, CV_8UC1, const_cast<std::uint8_t *>(current)),
                     cv::Mat(Height, Width, CV_8UC1, b), cv::Size(5, 5), 0);
    auto h = prior, best = prior;
    double initialScore = -2, bestScore = -2;
    for (unsigned iteration = 0; iteration < 17; ++iteration) {
        unsigned count = 0;
        double si = 0, sj = 0, ii = 0, jj = 0, ij = 0, gxx = 0, gyy = 0, gxy = 0;
        for (int y = 3; y < 141; y += 3) for (int x = 3; x < 77; x += 3) {
            double u, v;
            if (!point(h, x, y, u, v) || u < 2 || u >= 77 || v < 2 || v >= 141) continue;
            auto &s = samples[count++];
            s = {u, v, double(b[y * Width + x]), pixel(a, u, v),
                 (pixel(a, u + 1, v) - pixel(a, u - 1, v)) / 2,
                 (pixel(a, u, v + 1) - pixel(a, u, v - 1)) / 2};
            si += s.fixed; sj += s.moving; ii += s.fixed * s.fixed;
            jj += s.moving * s.moving; ij += s.fixed * s.moving;
            gxx += s.gx * s.gx; gyy += s.gy * s.gy; gxy += s.gx * s.gy;
        }
        if (count < 160) return false;
        const double vi = ii - si * si / count, vj = jj - sj * sj / count;
        if (vi < 50 * count || vj < 50 * count ||
            gxx * gyy - gxy * gxy < .005 * (gxx + gyy) * (gxx + gyy)) return false;
        const double score = (ij - si * sj / count) / std::sqrt(vi * vj);
        if (!iteration) {
            initialScore = score;
            // A mismatch is left to the original quality gate, never repaired
            // through an unconstrained registration or a geometry clamp.
            if (!std::isfinite(score) || score < .3 || score >= .985) return false;
        }
        if (score > bestScore && smallCorrection(prior, h)) { best = h; bestScore = score; }
        if (iteration == 16) break;
        const double gain = (ij - si * sj / count) / vi, offset = (sj - gain * si) / count;
        if (!std::isfinite(gain) || gain < .25 || gain > 4) return false;
        cv::Matx<double, 6, 6> normal = cv::Matx<double, 6, 6>::zeros();
        cv::Vec<double, 6> rhs = cv::Vec<double, 6>::all(0), step;
        for (unsigned k = 0; k < count; ++k) {
            const auto &s = samples[k];
            const double residual = s.moving - gain * s.fixed - offset;
            const double weight = std::min(1., 8 / (std::abs(residual) + 1e-8));
            const double u = (s.x - 40) / 40, v = (s.y - 72) / 72;
            const double jac[] = {s.gx * 40 * u, s.gx * 40 * v, s.gx * 40,
                                  s.gy * 72 * u, s.gy * 72 * v, s.gy * 72};
            for (unsigned i = 0; i < 6; ++i) {
                rhs[i] -= weight * jac[i] * residual;
                for (unsigned j = 0; j < 6; ++j) normal(i, j) += weight * jac[i] * jac[j];
            }
        }
        for (unsigned i = 0; i < 6; ++i) normal(i, i) += normal(i, i) * 1e-5 + 1e-6;
        if (!cv::solve(normal, rhs, step, cv::DECOMP_CHOLESKY)) return false;
        const cv::Matx33d normalized(1 + step[0], step[1], step[2], step[3], 1 + step[4], step[5], 0, 0, 1);
        const cv::Matx33d scale(1. / 40, 0, -1, 0, 1. / 72, -1, 0, 0, 1);
        h = scale.inv() * normalized * scale * h;
        if (!smallCorrection(prior, h)) break;
        h *= 1 / h(2, 2);
    }
    if (bestScore < .85 || bestScore < initialScore + .02) return false;
    // A grid or repeated ornament can provide two good but different answers.
    // Preserve the model rather than snapping to an arbitrary repeated cell.
    for (int distance = 4; distance <= 12; ++distance) for (int sign : {-1, 1})
        for (bool vertical : {false, true}) {
            cv::Matx33d shift = cv::Matx33d::eye();
            shift(vertical ? 1 : 0, 2) = sign * distance;
            if (imageScore(b, a, shift * best) >= bestScore - .02) return false;
        }
    refined = best;
    return true;
}
} // namespace pen::stream
