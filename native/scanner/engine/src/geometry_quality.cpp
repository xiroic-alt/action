#include "internal.hpp"
#include "image_motion.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace pen::stream {
namespace {
// Work coordinates are twice the registration thumbnail pixel centres. Sensor size and
// rotation have already been handled by preprocessing, not by this validator.
const cv::Matx33d up(2, 0, .5, 0, 2, .5, 0, 0, 1);
const cv::Matx33d down(.5, 0, -.25, 0, .5, -.25, 0, 0, 1);
bool jacobian(const cv::Matx33d &h, double x, double y, cv::Matx22d &j) {
    auto p = h * cv::Vec3d(x, y, 1);
    if (!std::isfinite(p[2]) || std::abs(p[2]) < 1e-10) return false;
    const double u = p[0] / p[2], v = p[1] / p[2];
    j = {(h(0, 0) - u * h(2, 0)) / p[2], (h(0, 1) - u * h(2, 1)) / p[2],
         (h(1, 0) - v * h(2, 0)) / p[2], (h(1, 1) - v * h(2, 1)) / p[2]};
    return std::all_of(std::begin(j.val), std::end(j.val), [](double n) { return std::isfinite(n); });
}
bool stretches(const cv::Matx22d &j, double &lo, double &hi) {
    const double det = cv::determinant(j);
    if (!std::isfinite(det) || det <= 1e-10) return false; // No reflected paper.
    double sum = 0;
    for (double n : j.val) sum += n * n;
    hi = std::sqrt((sum + std::sqrt(std::max(0., sum * sum - 4 * det * det))) * .5);
    lo = det / hi;
    return std::isfinite(lo) && std::isfinite(hi);
}
bool plausible(const cv::Matx33d &h, int rows = 144) {
    for (double n : h.val) if (!std::isfinite(n)) return false;
    double smallest = 1e30, largest = 0, sign = 0;
    for (double y : {0., double(rows), 2. * rows})
        for (double x : {0., 80., 160.}) {
            const double z = h(2, 0) * x + h(2, 1) * y + h(2, 2);
            if (!std::isfinite(z) || std::abs(z) < 1e-10 || (sign && sign * z <= 0))
                return false;
            sign = z;
            smallest = std::min(smallest, std::abs(z));
            largest = std::max(largest, std::abs(z));
            cv::Matx22d j;
            double lo, hi;
            if (!jacobian(h, x, y, j) || !stretches(j, lo, hi) || lo < .125 || hi > 8 || hi / lo > 12)
                return false;
        }
    return largest <= smallest * 8;
}
bool changedShape(const cv::Matx33d &now, const cv::Matx33d &before, int rows) {
    cv::Matx22d a, b;
    if (!jacobian(now, 80, rows, a) || !jacobian(before, 80, rows, b))
        return true;
    const auto relative = b.inv() * a;
    double lo, hi;
    if (!stretches(relative, lo, hi)) return true;
    const double angle = std::atan2(relative(1, 0) - relative(0, 1), relative(0, 0) + relative(1, 1));
    return std::abs(angle) > 8 * 3.141592653589793 / 180 || lo < .8 || hi > 1.25;
}
// No evidence is different from a mismatch: little overlap/texture must never
// be interpreted as a bad frame. Search only +/-2 thumbnail pixels to tolerate
// quantization/translation error, not a second unbounded registration engine.
double correlation(const std::uint8_t *now, const std::uint8_t *before, const cv::Matx33d &map,
                   int rows, bool dense = false, int band = -1, int pitch = 1) {
    double best = -2;
    const int offsets[][2] = {{0, 0}, {-2, 0}, {2, 0}, {0, -2}, {0, 2},
                              {-2, -2}, {2, -2}, {-2, 2}, {2, 2}};
    for (const auto &offset : offsets) {
        const int ox = offset[0], oy = offset[1];
        if (band >= 0 && (ox || oy)) break;
        const int y0 = band >= 0 ? 3 + band * rows / 3 : dense ? 1 : 5;
        const int y1 = band >= 0 ? (band + 1) * rows / 3 - 3 : rows - (dense ? 1 : 5);
        double sa = 0, sb = 0, aa = 0, bb = 0, ab = 0; unsigned n = 0;
        // Registration often supplies an affine map. Its denominator
        // is exactly one, including at subpixel displacements.
        const bool affine = map(2, 0) == 0 && map(2, 1) == 0 && map(2, 2) == 1;
        for (int y = y0; y < y1; y += dense ? pitch : (rows == 60 ? 2 : 4))
            for (int x = dense ? 0 : 5; x < (dense ? 80 : 75); x += dense ? pitch : 3) {
                double u = map(0, 0) * x + map(0, 1) * y + map(0, 2);
                double v = map(1, 0) * x + map(1, 1) * y + map(1, 2);
                if (!affine) {
                    const double z = map(2, 0) * x + map(2, 1) * y + map(2, 2);
                    if (!std::isfinite(z) || std::abs(z) < 1e-10)
                        continue;
                    u /= z;
                    v /= z;
                }
                const double qx = u + ox, qy = v + oy;
                if (!std::isfinite(qx) || !std::isfinite(qy) || qx < (dense ? 0 : 2) ||
                    qx >= (dense ? 79 : 77) || qy < (dense ? 0 : 2) || qy >= rows - (dense ? 1 : 3))
                    continue;
                const int ix = int(qx), iy = int(qy);
                const double ax = qx - ix, ay = qy - iy, a = now[y * 80 + x];
                const double b =
                    (before[iy * 80 + ix] * (1 - ax) + before[iy * 80 + ix + 1] * ax) * (1 - ay) +
                    (before[(iy + 1) * 80 + ix] * (1 - ax) + before[(iy + 1) * 80 + ix + 1] * ax) * ay;
                sa += a;
                sb += b;
                aa += a * a;
                bb += b * b;
                ab += a * b;
                ++n;
            }
        if (n < 160) continue;
        const double va = aa - sa * sa / n, vb = bb - sb * sb / n;
        if (va < 50 * n || vb < 50 * n) continue;
        best = std::max(best, (ab - sa * sb / n) / std::sqrt(va * vb));
        // Only the <.2 rejection is consumed. A valid match needs no further
        // offset search, particularly in ordinary small-angle streaming.
        if (best >= .2) return best;
    }
    return best;
}
// Vertical rules can keep intensity correlation high after jumping a
// whole printed row. For a large transverse step require independent
// evidence along the vertical axis in the actual overlapping image.
bool supportsRowShift(const uint8_t *now, const uint8_t *before, const cv::Matx33d &map) {
    const auto c = map * cv::Vec3d(40, 30, 1);
    if (std::abs(c[1] / c[2] - 30) < 5)
        return true;
    double aa = 0, bb = 0, ab = 0;
    unsigned count = 0;
    for (int y = 6; y < 54; y += 2)
        for (int x = 6; x < 74; x += 2) {
            auto v = map * cv::Vec3d(x, y, 1);
            const double u = v[0] / v[2], w = v[1] / v[2];
            if (!(u >= 5 && u < 74 && w >= 5 && w < 54))
                continue;
            const int ix = int(u), iy = int(w);
            const double fx = u - ix, fy = w - iy;
            auto sample = [&](int offset) {
                const auto *p = before + (iy + offset) * 80 + ix;
                return (1 - fy) * ((1 - fx) * p[0] + fx * p[1]) + fy * ((1 - fx) * p[80] + fx * p[81]);
            };
            const double a = int(now[(y + 1) * 80 + x]) - int(now[(y - 1) * 80 + x]);
            const double b = sample(1) - sample(-1);
            if (std::max(std::abs(a), std::abs(b)) < 12)
                continue;
            aa += a * a;
            bb += b * b;
            ab += a * b;
            ++count;
        }
    return count >= 12 && ab > .36 * std::sqrt(aa * bb);
}
} // namespace
cv::Matx33d GeometryQuality::refine(const cv::Matx33d &model, const std::uint8_t *gray,
                                   const std::shared_ptr<Budget> &budget, bool &changed) {
    changed = false;
    constexpr size_t Pixels = 80 * 144; // Legacy pairwise refinement only.
    if (rows_ != 144 || !hasModel_ || !used_ || !gray || !plausible(model))
        return model;
    const auto slot = (next_ + History - 1) % History;
    const auto relative = down * lastModel_.inv() * model * up;
    const auto predicted = poses_[slot] * up * relative * down;
    if (validate(predicted, gray)) return predicted;
    cv::Matx33d aligned;
    if (refineImageTransform(gray, images_.bytes() + slot * Pixels, relative, aligned, budget,
                             refinementScratch_)) {
        const auto candidate = poses_[slot] * up * aligned * down;
        if (plausible(candidate)) { changed = true; return candidate; }
    }
    return predicted;
}
const char *GeometryQuality::validate(const cv::Matx33d &pose, const std::uint8_t *gray,
                                      double ruleTravel) {
    diagnostic_.failure = GeometryDiagnostic::Failure::None;
    if (!plausible(pose, rows_)) {
        diagnostic_.failure = GeometryDiagnostic::Failure::InvalidTransform;
        diagnostic_.correlation = -2;
        diagnostic_.reference.fill(0);
        std::copy(std::begin(pose.val), std::end(pose.val), diagnostic_.pose.begin());
        return "geometry_unstable";
    }
    const size_t Pixels = 80 * rows_;
    // A pure translation has an unchanged Jacobian. Validate the most
    // recent overlap as well, even when the older shape test finds a match.
    if (checkTranslation_ && gray && used_) {
        const auto slot = (next_ + History - 1) % History;
        const auto map = down * poses_[slot].inv() * pose * up;
        double score = correlation(gray, images_.bytes() + slot * Pixels, map, rows_);
        // Sparse sampling can miss the only shared stroke at the edge.
        // Require positive evidence on the same pose with the original
        // acceptance threshold; a flat resample cannot rescue a mismatch.
        if (rows_ == 144 && score != -2 && score < .2) {
            const double dense = correlation(gray, images_.bytes() + slot * Pixels, map, rows_, true);
            if (dense >= .2)
                score = dense;
        }
        // A near-uniform border can correlate even when the final fit
        // collapses a whole letter. Check the independently measured
        // advance before committing this frame, including across windows.
        const auto center = map * cv::Vec3d(39.75, rows_ * .5 - .25, 1);
        const bool lostTravel =
            ruleTravel > 0 && !(std::abs(center[0] / center[2] - 39.75 - ruleTravel) <= 2.0);
        if (lostTravel || (score != -2 && score < .2) ||
            (rows_ == 60 && !supportsRowShift(gray, images_.bytes() + slot * Pixels, map))) {
            diagnostic_.failure = GeometryDiagnostic::Failure::ImageMismatch;
            diagnostic_.correlation = score;
            std::copy(std::begin(pose.val), std::end(pose.val), diagnostic_.pose.begin());
            std::copy(std::begin(poses_[slot].val), std::end(poses_[slot].val), diagnostic_.reference.begin());
            return "geometry_unstable";
        }
    }
    // At most eight references, no source images. Check the oldest overlapping
    // informative reference first, so a gradual tail turn cannot evade the
    // check merely because each individual angular increment is small.
    if (gray) for (unsigned i = 0; i < used_; ++i) {
        const unsigned slot = (next_ + History - used_ + i) % History;
        if (!changedShape(pose, poses_[slot], rows_))
            continue;
        const double score = correlation(gray, images_.bytes() + slot * Pixels,
                                         down * poses_[slot].inv() * pose * up, rows_);
        if (score == -2) continue;
        if (score < .2) {
            diagnostic_.failure = GeometryDiagnostic::Failure::ImageMismatch;
            diagnostic_.correlation = score;
            std::copy(std::begin(pose.val), std::end(pose.val), diagnostic_.pose.begin());
            std::copy(std::begin(poses_[slot].val), std::end(poses_[slot].val), diagnostic_.reference.begin());
            return "geometry_unstable";
        }
        break;
    }
    return nullptr;
}
// Compare the measured step as-is. Allow a blank region to abstain,
// but reject a contradictory row even if the centre matches well.
bool supportsUprightStep(const uint8_t *now, const uint8_t *last, const cv::Matx33d &step, bool fastSeed) {
    unsigned votes = 0;
    for (int band = 0; band < 3; ++band) {
        // A strong, well-textured band can confirm the search seed on
        // a regular subgrid. Preserve the full check for marginal bands.
        double score = fastSeed ? correlation(now, last, step, 144, true, band, 2) : -2;
        if (score < .92)
            score = correlation(now, last, step, 144, true, band);
        if (score == -2)
            continue;
        if (score < .72)
            return false;
        ++votes;
    }
    return votes >= 2;
}

// In a sparse table the window solver can shrink one column even
// though the individual border measurement is correct. Translate only
// the unpublished suffix. Require a better gradient match at the
// measured position in two independent bands before moving a pixel.
cv::Matx33d GeometryQuality::alignRule(const cv::Matx33d &pose, const uint8_t *gray, double travel) {
    auto shifted = [&](cv::Point2d d) {
        return cv::Matx33d(1,0,d.x, 0,1,d.y, 0,0,1) * pose;
    };
    const auto work = shifted(paperOffset_);
    if (!used_ || !gray || rows_ != 144 || !(travel > 3 && travel < 40) || !plausible(work))
        return work;
    const auto slot = (next_ + History - 1) % History;
    const auto &previous = poses_[slot];
    const auto map = down * previous.inv() * work * up;
    const cv::Vec3d anchor(39.75, 71.75, 1);
    const auto reached = map * anchor;
    const double error = travel + anchor[0] - reached[0] / reached[2];
    if (!(std::abs(error) > 2 && std::abs(error) <= 4.5))
        return work;
    const auto old = work * up * anchor;
    const auto target = previous * up * cv::Vec3d(anchor[0] + travel, reached[1] / reached[2], 1);
    const auto offset = paperOffset_ + cv::Point2d(target[0]/target[2] - old[0]/old[2],
                                                  target[1]/target[2] - old[1]/old[2]);
    const auto candidate = shifted(offset);
    const auto next = down * previous.inv() * candidate * up;
    const auto *prior = images_.bytes() + slot * 80 * rows_;
    if (!plausible(candidate) || !supportsUprightStep(gray, prior, next))
        return work;
    int votes = 0;
    for (int band = 0; band < 3; ++band) {
        double energy = 0, dot[2]{}, norm[2]{};
        for (int y = 3 + band * 48; y < (band + 1) * 48 - 3; y += 2) {
            for (int x = 2; x < 78; ++x) {
                const auto a = map * cv::Vec3d(x,y,1), b = next * cv::Vec3d(x,y,1);
                auto slope = [&](const cv::Vec3d &p) {
                    const double u = p[0]/p[2], v = p[1]/p[2];
                    if (!(u >= 2 && u < 77 && v >= 0 && v < 143))
                        return 1000;
                    const int k = cvRound(v)*80 + cvRound(u);
                    return prior[k+2] - prior[k-2];
                };
                const int before = slope(a), after = slope(b);
                if (before == 1000 || after == 1000) continue;
                const int d = gray[y*80+x+2] - gray[y*80+x-2];
                energy += d*d;
                norm[0] += before*before;
                norm[1] += after*after;
                dot[0] += d*before;
                dot[1] += d*after;
            }
        }
        if (energy < 12000 || norm[0] < 12000 || norm[1] < 12000) continue;
        const double a = dot[0] / std::sqrt(energy * norm[0]);
        const double b = dot[1] / std::sqrt(energy * norm[1]);
        if (b < a - .05) return work;
        votes += b > .70 && b > a + .12;
    }
    if (votes < 2) return work;
    paperOffset_ = offset;
    return candidate;
}

const char *GeometryQuality::accept(const cv::Matx33d &pose, const std::uint8_t *gray,
                                    const std::shared_ptr<Budget> &budget, double ruleTravel) {
    if (const char *reason = validate(pose, gray, ruleTravel))
        return reason;
    if (gray) {
        const size_t Pixels = 80 * rows_;
        if (!images_.size()) images_.allocate(History * Pixels, budget, budget->other);
        std::memcpy(images_.bytes() + next_ * Pixels, gray, Pixels);
        poses_[next_] = pose;
        next_ = (next_ + 1) % History; used_ = std::min(used_ + 1, History);
    }
    return nullptr;
}
} // namespace pen::stream
