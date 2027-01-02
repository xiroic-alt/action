#include "internal.hpp"
#include "image_motion.hpp"
#include <cmath>
#if defined(__ARM_NEON) && !defined(__aarch64__)
#include <arm_neon.h>
#endif
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <opencv2/imgproc.hpp>
#include <stdexcept>
namespace pen::stream {
SystemMemory systemMemory() {
    int fd = ::open("/proc/meminfo", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return {};
    char bytes[8192]; const auto n = read(fd, bytes, sizeof(bytes)-1); ::close(fd);
    if (n <= 0) return {};
    bytes[n] = 0;
    auto value = [&](const char *key) {
        const auto p = std::strstr(bytes, key);
        unsigned long long number = 0;
        if (!p || std::sscanf(p + std::strlen(key), "%llu", &number) != 1 ||
            number > std::numeric_limits<std::size_t>::max()/1024) return std::size_t(0);
        return std::size_t(number)*1024;
    };
    const auto total = value("MemTotal:"), available = value("MemAvailable:");
    return {total, available, total != 0 && std::strstr(bytes, "MemAvailable:") != nullptr && available <= total};
}
std::pair<std::size_t, std::size_t> rss(std::size_t *swap) {
    // Read-only procfs, no logging or file creation. Fixed-size buffer.
    int fd = ::open("/proc/self/status", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return {0, 0};
    char b[8192];
    ssize_t n = read(fd, b, sizeof(b) - 1);
    ::close(fd);
    if (n <= 0)
        return {0, 0};
    b[n] = 0;
    auto value = [&](const char *key) {
        auto p = std::strstr(b, key);
        std::size_t v = 0;
        if (p) {
            p += std::strlen(key);
            while (*p == ' ' || *p == '\t')
                ++p;
            while (*p >= '0' && *p <= '9')
                v = v * 10 + (*p++ - '0');
        }
        return v * 1024;
    };
    if (swap) *swap = value("VmSwap:");
    return {value("VmRSS:"), value("VmHWM:")};
}
cv::Mat rotateY(const cv::Mat &in, Rotation r) {
    cv::Mat out;
    switch (r) {
    case Rotation::None:
        return in;
    case Rotation::Clockwise90:
        cv::rotate(in, out, cv::ROTATE_90_CLOCKWISE);
        break;
    case Rotation::HalfTurn:
        cv::rotate(in, out, cv::ROTATE_180);
        break;
    case Rotation::CounterClockwise90:
        cv::rotate(in, out, cv::ROTATE_90_COUNTERCLOCKWISE);
        break;
    }
    return out;
}
cv::Matx33d rawToWork(int w, int h, Rotation r, int tw, int th) {
    cv::Matx33d R = cv::Matx33d::eye();
    int ow = w, oh = h;
    if (r == Rotation::CounterClockwise90) {
        R = {0, 1, 0, -1, 0, double(w - 1), 0, 0, 1};
        ow = h;
        oh = w;
    }
    if (r == Rotation::Clockwise90) {
        R = {0, -1, double(h - 1), 1, 0, 0, 0, 0, 1};
        ow = h;
        oh = w;
    }
    if (r == Rotation::HalfTurn)
        R = {-1, 0, double(w - 1), 0, -1, double(h - 1), 0, 0, 1};
    double sx = double(tw) / ow, sy = double(th) / oh;
    return cv::Matx33d(sx, 0, (sx - 1) * .5, 0, sy, (sy - 1) * .5, 0, 0, 1) * R;
}
double Selection::texture(const cv::Mat &s) {
    // Squared difference between the original two vertically separated patches.
    double sum = 0;
    int y0 = s.rows / 5, dy = s.rows / 2 - y0, half = s.cols / 2;
    for (int y = 0; y < dy; ++y)
        for (int x = 0; x < half; ++x) {
            int v = int(s.at<std::uint8_t>(y + y0, x)) - s.at<std::uint8_t>(y + s.rows / 2, x);
            sum += v * v;
        }
    return sum / (dy * half);
}
bool Selection::accept(const cv::Mat &upright) {
    cv::Mat small;
    resizeCamera(upright, small, 96, 144);
    bool accepted = false;
    if (texture(small) >= 100 && !previous.empty()) {
        cv::Mat correlation;
        cv::matchTemplate(previous, small(cv::Rect(4, 14, 32, 116)), correlation,
                          cv::TM_CCOEFF_NORMED);
        double best;
        cv::Point position;
        cv::minMaxLoc(correlation, nullptr, &best, nullptr, &position);
        accepted = best <= .99 || position.x > 4 || position.y > 14;
    }
    previous = std::move(small);
    return accepted;
}
// The legacy texture gate sees only two left-side patches. Look for local
// contrast in every tile, including isolated letters at either paper edge.
static bool visibleInk(const cv::Mat &gray) {
    for (int y = 0; y < gray.rows; y += 24) {
        for (int x = 0; x < gray.cols; x += 20) {
            unsigned gradient = 0, strong = 0;
            for (int j = y; j < std::min(gray.rows, y + 24); ++j) {
                const auto *p = gray.ptr<uint8_t>(j);
                const auto *q = gray.ptr<uint8_t>(std::min(j + 2, gray.rows - 1));
                for (int i = x; i < x + 20; ++i) {
                    int d = std::max(std::abs(p[i] - q[i]),
                                     std::abs(p[i] - p[std::min(i + 2, gray.cols - 1)]));
                    gradient += d * d;
                    strong += d >= 10;
                }
            }
            if (strong >= 10 && gradient >= unsigned(std::min(24, gray.rows - y) * 20 * 16))
                return true;
        }
    }
    return false;
}

// Exact 3x3 binomial blur with reflected borders. Three rows of partial
// sums keep in-place precision refinement independent of image height.
void contactBlur(const cv::Mat &src, cv::Mat &dst) {
    CV_Assert(src.type() == CV_8U && src.cols >= 2 && src.cols <= 160 && src.rows >= 2);
    dst.create(src.size(), CV_8U);
    uint16_t ring[3][160];
    for (int y = 0; y <= src.rows; ++y) {
        if (y < src.rows) {
            const auto *row = src.ptr<uint8_t>(y);
            auto *v = ring[y % 3];
            v[0] = 2 * (row[0] + row[1]);
            int x = 1;
#if defined(__ARM_NEON) && !defined(__aarch64__)
            for (; x + 8 < src.cols; x += 8) {
                const auto sides = vaddl_u8(vld1_u8(row + x - 1), vld1_u8(row + x + 1));
                vst1q_u16(v + x, vmlal_u8(sides, vld1_u8(row + x), vdup_n_u8(2)));
            }
#endif
            for (; x < src.cols - 1; ++x)
                v[x] = row[x - 1] + 2 * row[x] + row[x + 1];
            v[src.cols - 1] = 2 * (row[src.cols - 2] + row[src.cols - 1]);
        }
        if (!y)
            continue;
        const auto *a = ring[std::abs(y - 2) % 3], *b = ring[(y - 1) % 3],
                   *c = y == src.rows ? a : ring[y % 3];
        auto *out = dst.ptr<uint8_t>(y - 1);
        int x = 0;
#if defined(__ARM_NEON) && !defined(__aarch64__)
        for (; x + 8 <= src.cols; x += 8) {
            const auto sides = vaddq_u16(vld1q_u16(a + x), vld1q_u16(c + x));
            vst1_u8(out + x, vrshrn_n_u16(vaddq_u16(sides, vshlq_n_u16(vld1q_u16(b + x), 1)), 4));
        }
#endif
        for (; x < src.cols; ++x)
            out[x] = (a[x] + 2 * b[x] + c[x] + 8) >> 4;
    }
}

// A small contact field does not need a transform or a full integral image
// per search. Sample the template, not the offsets: retain the entire score
// map, competing peaks and subpixel neighbourhood at the original pitch.
void contactScores(const cv::Mat &image, const cv::Mat &patch, cv::Mat &scores, int step) {
    CV_Assert(image.type() == CV_8UC1 && patch.type() == image.type() &&
              image.cols <= 80 && image.rows <= 144 && patch.cols <= image.cols &&
              patch.rows <= image.rows && !patch.empty());
    const int cols = image.cols - patch.cols + 1, rows = image.rows - patch.rows + 1;
    scores.create(rows, cols, CV_32FC1);
    CV_Assert(step >= 2 && step <= 4);
    int sa = 0, aa = 0, n = 0;
    for (int y = 1; y < patch.rows; y += step) {
        const auto *p = patch.ptr<uint8_t>(y);
        for (int x = 1; x < patch.cols; x += step) {
            sa += p[x];
            aa += p[x] * p[x];
            ++n;
        }
    }
    const double va = double(n) * aa - double(sa) * sa;
    auto correlation = [&](int sb, int bb, int ab) {
        const double vb = double(n) * bb - double(sb) * sb;
        return va > 0 && vb > 0 ? float((double(n) * ab - double(sa) * sb) / std::sqrt(va * vb)) : -1.f;
    };
    if (va <= 0) {
        scores.setTo(-1);
        return;
    }
    for (int dy = 0; dy < rows; ++dy) {
        auto *out = scores.ptr<float>(dy);
        int dx = 0;
#if defined(__ARM_NEON) && !defined(__aarch64__)
        // Evaluate eight neighbouring offsets together. Each lane has at
        // most 40*72 byte pairs, so even the squares fit in 32 bits.
        for (; cols >= 8 && dx < cols; dx += 8) {
            // Reuse a few lanes at the right edge instead of scalar tails.
            dx = std::min(dx, cols - 8);
            uint32x4_t s0{}, s1{}, b0{}, b1{}, a0{}, a1{};
            for (int y = 1; y < patch.rows; y += step) {
                const auto *p = patch.ptr<uint8_t>(y);
                const auto *q = image.ptr<uint8_t>(y + dy) + dx;
                for (int x = 1; x < patch.cols; x += step) {
                    const auto v = vld1_u8(q + x);
                    const auto t = vmovl_u8(v), b = vmull_u8(v, v), a = vmull_u8(v, vdup_n_u8(p[x]));
                    s0 = vaddw_u16(s0, vget_low_u16(t));
                    s1 = vaddw_u16(s1, vget_high_u16(t));
                    b0 = vaddw_u16(b0, vget_low_u16(b));
                    b1 = vaddw_u16(b1, vget_high_u16(b));
                    a0 = vaddw_u16(a0, vget_low_u16(a));
                    a1 = vaddw_u16(a1, vget_high_u16(a));
                }
            }
            uint32_t sb[8], bb[8], ab[8];
            vst1q_u32(sb, s0); vst1q_u32(sb + 4, s1);
            vst1q_u32(bb, b0); vst1q_u32(bb + 4, b1);
            vst1q_u32(ab, a0); vst1q_u32(ab + 4, a1);
            for (int i = 0; i < 8; ++i)
                out[dx + i] = correlation(sb[i], bb[i], ab[i]);
        }
#endif
        for (; dx < cols; ++dx) {
            int sb = 0, bb = 0, ab = 0;
            for (int y = 1; y < patch.rows; y += step) {
                const auto *p = patch.ptr<uint8_t>(y);
                const auto *q = image.ptr<uint8_t>(y + dy) + dx;
                for (int x = 1; x < patch.cols; x += step) {
                    sb += q[x];
                    bb += q[x] * q[x];
                    ab += p[x] * q[x];
                }
            }
            out[dx] = correlation(sb, bb, ab);
        }
    }
}

// A stationary lamp edge can keep winning in the outer tiles when the
// last letters leave the field. Count changed interior structure after
// subtracting the reported small shift. Smooth shading alone is not ink.
static bool lostOverlap(const cv::Mat &now, const cv::Mat &before, cv::Point d) {
    int changed = 0;
    for (int y = 8; y < 52; y += 2) {
        const auto *a = now.ptr<uint8_t>(y);
        const auto *b = before.ptr<uint8_t>(y + d.y);
        for (int x = 9; x < 72; x += 2) {
            const int dx = a[x + 2] - a[x - 2];
            const int prior = b[x + d.x + 2] - b[x + d.x - 2];
            if (std::abs(dx - prior) > 21 && ++changed >= 12)
                return true;
        }
    }
    return false;
}

// A uniform leading margin can contain a long horizontal rule, or
// the very edge of a border moving out of view. Neither locates travel
// along the line. Keep the latest candidate until paper detail arrives.
static bool leadingMargin(const cv::Mat &image) {
    const int left = image.cols / 8;
    unsigned details = 0;
    for (int y = 2; y < image.rows - 2; ++y) {
        const auto *row = image.ptr<uint8_t>(y);
        for (int x = left; x < image.cols - 2; ++x) {
            const int dx = std::abs(row[x + 2] - row[x - 2]);
            if (dx < std::max(10, std::min(33, (row[x - 2] + row[x + 2]) / 4)))
                continue;
            const int dy = std::abs(image.ptr<uint8_t>(y + 2)[x] - image.ptr<uint8_t>(y - 2)[x]);
            if (dx > dy && ++details >= 6)
                return false;
        }
    }
    return true;
}

// A stationary page edge can provide hundreds of strong gradients in
// one direction but no reference along the edge. Hold only the newest
// such start candidate. Never apply this filter after the first anchor.
static bool edgeOnlyStart(const cv::Mat &image) {
    int detail = 0, inside = 0, clipped = 0, left = 0, right = 0;
    for (int y = 3; y < image.rows - 3; ++y) {
        const auto *row = image.ptr<uint8_t>(y);
        for (int x = 3; x < image.cols - 3; ++x) {
            const int dx = std::abs(row[x+2] - row[x-2]);
            const int dy = std::abs(image.ptr<uint8_t>(y+2)[x] - image.ptr<uint8_t>(y-2)[x]);
            if (x >= 24 && x < image.cols - 16) {
                if (std::max(dx,dy) >= 24 && ++inside >= 200)
                    return false;
                clipped += row[x] >= 250;
            }
            detail += dy > 24 && 2*dy > dx;
            left += x < 24 && dx >= 32;
            right += x >= image.cols - 16 && dx >= 32;
        }
    }
    return (detail < 24 && left > image.rows && right > image.rows) ||
           (left > image.rows && !inside && clipped > (image.cols - 40) * (image.rows - 6) * 9 / 10);
}

bool Selection::acceptMotion(const cv::Mat &upright, penchat_scan::DarkPaperTone *tone,
                             const penchat_scan::DarkPaperTone *last, Frame *field,
                             const cv::Mat &reduced, const ImageMotion *motion, Frame *frame,
                             bool contact) {
    cv::Mat small;
    if (!reduced.empty()) {
        CV_Assert(!field && !tone && reduced.size() == cv::Size(80, 144) && reduced.type() == CV_8U);
        cv::GaussianBlur(reduced, small, {3, 3}, 0);
    } else if (field)
        cv::resize(upright, small, {80, 60}, 0, 0, cv::INTER_AREA);
    else
        resizeCamera(upright, small, 80, 144);
    if (tone) {
        penchat_scan::PaperHistogram hist;
        for (int y = 0; y < small.rows; y += 2)
            for (int x = 0; x < small.cols; x += 2)
                hist.add(small.ptr<uint8_t>(y)[x]);
        *tone = penchat_scan::DarkPaperTone::estimateDimWhite(hist);
        // A thin line may cover less than 10% of the field. Do not
        // oscillate between the legacy gain and paper tone when a word
        // crosses that percentile. Still require a non-flat sheet.
        if (!tone->enabled() && tone->paper >= 8 && tone->paper < 220 &&
            tone->paper - hist.percentile(2) >= 20)
            tone->target = std::min(220, 4 * tone->paper);
        if (last) tone->stabilizeDimWhite(*last);
        if (tone->enabled()) tone->apply(small.data, small.data, small.total());
    }
    // Keep the unblurred area average for geometry checks and the tracker.
    // Rejected frames never allocate persistent thumbnail pages.
    cv::Mat original;
    if (field) {
        original = std::move(small);
        cv::GaussianBlur(original, small, {3, 3}, 0);
    } else if (contact) {
        // Selection consumes the blurred copy. The unmodified sample
        // can seed the match owner without a second camera resize.
        contactSample = std::move(small);
        contactBlur(contactSample, small);
    } else if (reduced.empty())
        cv::GaussianBlur(small, small, {3, 3}, 0);
    auto keepThumbnail = [&] {
        if (!field)
            return;
        field->model.allocate(original.total(), field->budget, field->budget->frames);
        std::memcpy(field->match(), original.data, original.total());
    };
    duplicate = false;
    motionEligible_ = visibleInk(small);
    bool sparse = false;
    if (!reduced.empty() && !previous.empty()) {
        // Keep more of the last word and the leading edge of the next.
        // Independent sensor noise alone is not paper motion.
        cv::Scalar mean, sigma;
        cv::meanStdDev(small.colRange(16, 64), mean, sigma);
        sparse = sigma[0] < 14;
        if (!motionEligible_ && sparse && motion && frame && motion->grain(*frame, reduced)) {
            motionEligible_ = true;
            motionTail_ = false;
            previous = std::move(small);
            return true;
        }
    }
    if (!motionEligible_) return false;
    motionTail_ = false;
    if (previous.empty()) {
        if (frame && (leadingMargin(small) || ((contact || !reduced.empty()) && edgeOnlyStart(small)))) {
            motionTail_ = true;
            return false;
        }
        if (field)
            lastSelectedSequence_ = field->sequence;
        keepThumbnail();
        previous = std::move(small);
        return true;
    }

    // Test stationarity *before* the ambiguous peak rule. Ignore a common
    // exposure offset, but never classify a local new stroke by global RMS alone.
    cv::Mat delta;
    cv::subtract(small, previous, delta, cv::noArray(), CV_16S);
    cv::Scalar mean, sigma;
    cv::meanStdDev(delta, mean, sigma);
    if (sigma[0] <= (sparse ? 1.1 : 2.7) && std::abs(mean[0]) < 14) {
        int changed = 0;
        for (int y = 0; y < delta.rows && changed < 8; ++y)
            for (int x = 0; x < delta.cols; ++x)
                changed += std::abs(delta.ptr<short>(y)[x] - mean[0]) > 12;
        if (changed < 8) { duplicate = true; return false; }
    }
    if (field) {
        cv::Point delta;
        const bool voted = paperShift(small, previous, delta);
        // A stationary bezel or parallel rules may win the tile vote
        // while the paper is moving. Don't lose the entire overlap by
        // coalescing high-contrast changes as a zero-displacement frame.
        const auto elapsed =
            field->sequence > lastSelectedSequence_ ? field->sequence - lastSelectedSequence_ : 0;
        const bool smallStep = voted && delta.dot(delta) < 36 && std::abs(delta.y) < 4;
        bool missed = smallStep &&
            ((delta.dot(delta) <= 2 && sigma[0] > 10 && elapsed >= 2 && recentTravel_ * elapsed >= 6) ||
             (elapsed >= 2 && sigma[0] > 4 && lostOverlap(small, previous, delta)));
        // A provisional blank may still be useful if another image
        // follows. Do not force a zero-motion lamp vote into the stream.
        if (missed && delta.dot(delta) <= 2 && emptyPaperEndpoint(upright))
            missed = false;
        const bool measured = voted && !missed;
        keepThumbnail();
        field->hasCoarseShift = measured;
        field->coarseShift = delta;
        const bool accepted = !measured || delta.dot(delta) >= 36 || std::abs(delta.y) >= 4;
        if (accepted) {
            if (measured && elapsed)
                recentTravel_ = cv::norm(delta) / elapsed;
            else
                recentTravel_ *= .8;
            lastSelectedSequence_ = field->sequence;
            previous = std::move(small);
        } else
            motionTail_ = true;
        return accepted;
    }
    cv::Mat correlation;
    const auto part = small(cv::Rect(10, 16, 60, 112));
    const bool steady = contact && frame && motion && motion->steadyContact(*frame);
    if (contact) {
        // Include three extra forward offsets for near-horizontal passes.
        // A distant or ambiguous peak still has to win the full search.
        // Compute the central rows once. If a close candidate needs
        // full confirmation, only the two outer strips are still missing.
        const int rows = previous.rows - part.rows + 1;
        correlation.create(rows, previous.cols - part.cols + 1, CV_32F);
        auto fill = [&](int first, int end) {
            cv::Mat scores = correlation.rowRange(first, end);
            contactScores(previous.rowRange(first, end + part.rows - 1), part, scores);
        };
        fill(9, 24);
        double inside;
        cv::Point peak;
        cv::minMaxLoc(correlation(cv::Rect(3, 9, 18, 15)), nullptr, &inside, nullptr, &peak);
        // A peak already outside the retention radius (or a stronger
        // competitor outside the box) can only select this frame.
        if (inside < .95 || (peak.x >= 15 && (inside < .98 ||
            (peak.y != 7 && !(steady && peak.x == 15 && std::abs(peak.y - 7) == 1))))) {
            previous = std::move(small);
            return true;
        }
        // A close peak must still beat all competitors, including distant
        // repeated rules. Use the original complete map and acceptance test.
        fill(0, 9);
        fill(24, rows);
    } else
        cv::matchTemplate(previous,part,correlation,cv::TM_CCOEFF_NORMED);
    double best;cv::Point at;
    cv::minMaxLoc(correlation,nullptr,&best,nullptr,&at);
    double second=-2;
    for(int y=0;y<correlation.rows;++y)for(int x=0;x<correlation.cols;++x)
        if(std::abs(x-at.x)>2 || std::abs(y-at.y)>2)
            second=std::max(second,double(correlation.at<float>(y,x)));
    const double distance=std::hypot(double(at.x-10),double(at.y-16));
    // Only coalesce a uniquely matched, nearly horizontal exposure
    // with at least 87.5% overlap. Accumulate from the last selected
    // frame and preserve the newest endpoint for a possible release.
    // A one-row transverse displacement is safe to coalesce only during
    // an already stable run, never at a corner or a change of speed.
    const bool close = contact && at.x >= 18 && at.x <= 20 && best >= .98 && best - second >= .06 &&
                       (at.y == 16 || (steady && at.x == 18 && std::abs(at.y-16) == 1));
    const bool accepted =
        !std::isfinite(best) || best < .95 || best - second < .02 || distance >= (sparse ? 3 : close ? 11 : 8);
    if(accepted)previous=std::move(small);
    else motionTail_=true; // Preserve the latest novel endpoint on normal seal.
    return accepted;
}
cv::Matx33d WindowGeometry::construct(const y07::DecodedFrame &f, float x, float y, float scale) {
    float a = float(double(f.angle_degrees) * 3.141592653589793 / 180.0), c = std::cos(a),
          s = std::sin(a);
    std::array<cv::Point2f, 4> src{{{0, 288}, {0, 0}, {160, 0}, {160, 288}}};
    std::array<cv::Point2f, 4> dst{
        {{0, 144}, {0, -144}, {160 + f.x2, -144 + f.y2}, {160 + f.x3, 144 + f.y3}}};
    for (auto &p : dst) {
        float px = p.x * c - p.y * s, py = p.x * s + p.y * c;
        p = {px * scale + x * 2, py * scale + y * 2 + 144};
    }
    auto H = cv::getPerspectiveTransform(src.data(), dst.data());
    cv::Matx33d h;
    std::memcpy(h.val, H.ptr<double>(), sizeof(h.val));
    for (double v : h.val)
        if (!std::isfinite(v))
            throw std::runtime_error("non_finite_geometry");
    return h;
}
std::vector<Pose> WindowGeometry::consume(std::uint64_t start,
                                          const std::vector<y07::DecodedFrame> &now, unsigned valid,
                                          bool last) {
    if (valid == 0 || valid > 32 || now.size() != 32 || start != next_ ||
        (hasPrevious_ && start != previousStart_ + 24))
        throw std::runtime_error("window_range_mismatch");
    const unsigned count = last ? valid : 24;
    if (!last && valid != 32)
        throw std::runtime_error("short_non_final_window");
    std::vector<Pose> out;
    out.reserve(count);
    float x = 0, y = 0, scale = 0;
    for (unsigned i = 0; i < count; ++i) {
        // The observed streaming overload gives the earlier window priority
        // on its eight shared frames. Do not substitute the offline averager.
        const auto &f = (hasPrevious_ && i < 8) ? previous_[24 + i] : now[i];
        x += f.dx;
        y += f.dy;
        scale += f.scale_delta;
        out.push_back({start + i, construct(f, x + float(carryX_), y + float(carryY_),
                                            scale + float(carryScale_) + 1.f)});
    }
    // Original streaming state truncates accumulated coordinates at each commit.
    carryX_ = int(x + float(carryX_));
    carryY_ = int(y + float(carryY_));
    carryScale_ = int(scale + float(carryScale_));
    std::copy(now.begin(), now.end(), previous_.begin());
    previousStart_ = start;
    hasPrevious_ = !last;
    next_ = start + count;
    return out;
}
std::vector<Pose> WindowGeometry::pending() const {
    if (!hasPrevious_)
        return {};
    std::vector<Pose> out;
    out.reserve(8);
    float x = 0, y = 0, scale = 0;
    for (unsigned i = 24; i < 32; ++i) {
        const auto &f = previous_[i];
        x += f.dx;
        y += f.dy;
        scale += f.scale_delta;
        out.push_back({previousStart_ + i, construct(f, x + float(carryX_), y + float(carryY_),
                                                     scale + float(carryScale_) + 1.f)});
    }
    return out;
}
std::vector<Pose> WindowGeometry::flush() {
    auto out = pending();
    if (hasPrevious_) next_ = previousStart_ + 32;
    hasPrevious_ = false;
    return out;
}
} // namespace pen::stream
