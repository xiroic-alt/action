#include "image_motion.hpp"
#include <algorithm>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif
#include <cmath>
#include <opencv2/imgproc.hpp>

namespace pen::stream {
// Area averaging keeps thin strokes in the reduced field. Never stretch
// sensor pixels to the network shape for either level of image tracking.
cv::Mat Frame::detail() {
  cv::Mat image;
  cv::resize(raw(), image, {160, 120}, 0, 0, cv::INTER_AREA);
  if (darkPaper.enabled())
    darkPaper.apply(image.data, image.data, image.total());
  return image;
}

// High-contrast edges fixed to the camera can win the zero-shift vote
// even while paper moves. Remove only coincident gradients from the
// motion evidence. Never mask the source image or the final composite.
static void suppressStationary(cv::Mat &a, cv::Mat &b) {
  // Keep coincident letter strokes when the surrounding image differs.
  // Suppress only fixed runs, including the blurred shoulder of a bezel.
  for (int x = 0; x < a.cols; ++x) {
    int start = 0;
    for (int y = 0; y <= a.rows; ++y) {
      if (y < a.rows) {
        const float u = a.at<float>(y, x), v = b.at<float>(y, x);
        if (std::abs(u - v) < .15f * std::abs(u + v))
          continue;
      }
      if (y - start >= 16)
        for (int row = start; row < y; ++row)
          a.at<float>(row, x) = b.at<float>(row, x) = 0;
      start = y + 1;
    }
  }
}

// Edges of the sheet matter: a centre-only crop misses leading/trailing
// words. Each tile has one vote, so a high contrast stationary housing edge
// has limited weight. Reject ambiguous matches and patches with little detail.
bool paperShift(const cv::Mat &now, const cv::Mat &before, cv::Point &shift) {
  CV_Assert(now.size() == cv::Size(80, 60) && now.size() == before.size());
  cv::Mat dx, prior;
  cv::Sobel(now, dx, CV_32F, 1, 0);
  cv::Sobel(before, prior, CV_32F, 1, 0);
  suppressStationary(dx, prior);
  struct Vote {
    cv::Point d;
    double weight;
  };
  std::array<Vote, 12> votes{};
  int count = 0;
  cv::Mat scores;
  for (int y = 0; y < 60; y += 20)
    for (int x = 0; x < 80; x += 20) {
      const cv::Rect tile(x, y, 20, 20);
      const auto patch = dx(tile);
      if (cv::norm(patch, cv::NORM_L2SQR) < 400 * 12 * 12)
        continue;
      const auto search = cv::Rect(x - 9, y - 9, 46, 38) & cv::Rect(0, 0, 80, 60);
      cv::matchTemplate(prior(search), patch, scores, cv::TM_CCOEFF_NORMED);
      double peak, second;
      cv::Point at;
      cv::minMaxLoc(scores, nullptr, &peak, nullptr, &at);
      if (!(peak > .60))
        continue;
      scores(cv::Rect(at.x - 2, at.y - 2, 5, 5) & cv::Rect(0, 0, scores.cols, scores.rows)).setTo(-2);
      cv::minMaxLoc(scores, nullptr, &second);
      if (peak - second < .05)
        continue;
      votes[count++] = {at + search.tl() - tile.tl(), peak};
    }
  double best = 0;
  unsigned support = 0;
  for (int i = 0; i < count; ++i) {
    unsigned n = 0;
    double sum = 0;
    for (int j = 0; j < count; ++j) {
      const auto delta = votes[i].d - votes[j].d;
      if (delta.dot(delta) <= 4) {
        sum += votes[j].weight;
        ++n;
      }
    }
    if (sum > best) {
      shift = votes[i].d;
      best = sum;
      support = n;
    }
  }
  return support >= 2 && support * 2 > unsigned(count);
}

// Match a small, high-pass contact patch at full density. On ARMv7,
// starting a DFT for each 20x26 tile costs more than the dot products.
// Slide the target moments across the row, keeping all candidate lags.
void textureScores(const cv::Mat &field, const cv::Mat &tile, cv::Mat &scores) {
  if (tile.rows != 26 || tile.cols != 20) {
    cv::matchTemplate(field, tile, scores, cv::TM_CCOEFF_NORMED);
    return;
  }
  CV_Assert(field.type() == CV_32F && tile.type() == CV_32F && field.cols <= 80 &&
            field.cols >= tile.cols && field.rows >= tile.rows);
  constexpr int tileWidth = 20, tileHeight = 26;
  const int width = field.cols - tileWidth + 1, height = field.rows - tileHeight + 1;
  scores.create(height, width, CV_32F);
  constexpr int count = tileWidth * tileHeight;
  double sum = 0, square = 0;
  for (int y = 0; y < tileHeight; ++y) {
    const auto *p = tile.ptr<float>(y);
    for (int x = 0; x < tileWidth; ++x) {
      const double a = p[x];
      sum += a;
      square += a * a;
    }
  }
  const double variance = square - sum * sum / count;
  if (variance <= 1e-12 * square) {
    scores.setTo(1);
    return;
  }
  double columns[80]{}, squares[80]{};
  auto add = [&](int y, double sign) {
    const auto *p = field.ptr<float>(y);
    for (int x = 0; x < field.cols; ++x) {
      const double v = p[x];
      columns[x] += sign * v;
      squares[x] += sign * v * v;
    }
  };
  for (int y = 0; y < tileHeight - 1; ++y)
    add(y, 1);
  for (int y = 0; y < height; ++y) {
    if (y)
      add(y - 1, -1);
    add(y + tileHeight - 1, 1);
    auto *row = scores.ptr<float>(y);
    int x = 0;
#if defined(__ARM_NEON)
    for (; width >= 8 && x < width; x += 8) {
      // Re-evaluate the final overlapping lanes instead of reading into the next row.
      x = std::min(x, width - 8);
      float32x4_t a = vdupq_n_f32(0), b = a, c = a, d = a;
      for (int j = 0; j < tileHeight; ++j) {
        const float *p = tile.ptr<float>(j), *q = field.ptr<float>(y + j) + x;
        for (int k = 0; k < tileWidth; k += 2) {
          const auto v = vld1_f32(p + k);
          a = vmlaq_lane_f32(a, vld1q_f32(q + k), v, 0);
          b = vmlaq_lane_f32(b, vld1q_f32(q + k + 4), v, 0);
          c = vmlaq_lane_f32(c, vld1q_f32(q + k + 1), v, 1);
          d = vmlaq_lane_f32(d, vld1q_f32(q + k + 5), v, 1);
        }
      }
      vst1q_f32(row + x, vaddq_f32(a, c));
      vst1q_f32(row + x + 4, vaddq_f32(b, d));
    }
#endif
    for (; x < width; ++x) {
      float even = 0, odd = 0;
      for (int j = 0; j < tileHeight; ++j) {
        const float *p = tile.ptr<float>(j), *q = field.ptr<float>(y + j) + x;
        for (int k = 0; k < tileWidth; k += 2) {
          even += p[k] * q[k];
          odd += p[k + 1] * q[k + 1];
        }
      }
      row[x] = even + odd;
    }
    double target = 0, energy = 0;
    for (int i = 0; i < tileWidth - 1; ++i) {
      target += columns[i];
      energy += squares[i];
    }
    for (int i = 0; i < width; ++i) {
      target += columns[i + tileWidth - 1];
      energy += squares[i + tileWidth - 1];
      const double v = energy - target * target / count;
      const double covariance = row[i] - sum * target / count;
      const double denom = std::sqrt(variance * std::max(0., v));
      row[i] = denom > 0 ? float(std::max(-1., std::min(1., covariance / denom))) : 0.f;
      target -= columns[i];
      energy -= squares[i];
    }
  }
}

namespace {
using H = cv::Matx33d;
using P = cv::Point2d;
const H up(2, 0, .5, 0, 2, .5, 0, 0, 1), down = up.inv();
P project(const H &m, P p) {
  auto v = m * cv::Vec3d(p.x, p.y, 1.);
  return {v[0] / v[2], v[1] / v[2]};
}

// Reject competing correlation peaks. In particular a grid pitch is not
// evidence of forward motion even if its correlation is perfect.
bool coarse(const cv::Mat &now, const cv::Mat &before, cv::Point &shift, bool native = false, bool corner = false) {
  const cv::Rect patch = now.rows == 60 ? cv::Rect(8, 8, 54, 44)
                         : corner       ? cv::Rect(4, 10, 46, 124)
                                        : cv::Rect(9, 18, 33, 108);
  cv::Mat scores;
  // A long horizontal edge can dominate raw intensity correlation. Use
  // horizontal derivatives to discriminate offsets along that edge.
  cv::Mat src, dst;
  cv::Sobel(now, src, CV_32F, 1, 0);
  cv::Sobel(before, dst, CV_32F, 1, 0);
  if (native) {
    src.convertTo(src, CV_8U, .125, 128);
    dst.convertTo(dst, CV_8U, .125, 128);
    contactScores(dst, src(patch), scores);
  } else
    cv::matchTemplate(dst, src(patch), scores, cv::TM_CCOEFF_NORMED);
  double best, second;
  cv::Point peak;
  cv::minMaxLoc(scores, nullptr, &best, nullptr, &peak);
  if (!(best >= .60))
    return false;
  scores(cv::Rect(peak.x - 2, peak.y - 2, 5, 5) & cv::Rect(0, 0, scores.cols, scores.rows))
      .setTo(-2);
  cv::minMaxLoc(scores, nullptr, &second);
  shift = peak - patch.tl();
  return best - second > .045;
}

// Match a corner in a small neighbourhood, with a bounded parabolic
// subpixel fit. Do not extrapolate from a peak on the search boundary.
template<int Step = 1>
bool patch(const cv::Mat &a, const cv::Mat &b, cv::Point p, cv::Point prediction, P &q) {
  const cv::Rect target(prediction.x - 9, prediction.y - 9, 19, 19);
  if ((target & cv::Rect(0, 0, b.cols, b.rows)) != target)
    return false;
  // A fixed 7x7 search over 13x13 bytes is cheaper on RK3566 than
  // setting up DFT buffers and integral images per corner and direction.
  int sa = 0, aa = 0;
  // Sample the same support at half density on the small contact
  // sensor. Keep every candidate displacement and the reverse check.
  constexpr int side = 12 / Step + 1, area = side * side;
  for (int y = -6; y <= 6; y += Step) {
    const auto *row = a.ptr<uint8_t>(p.y + y) + p.x - 6;
    for (int x = 0; x < 13; x += Step) {
      sa += row[x];
      aa += row[x] * row[x];
    }
  }
  const int va = area * aa - sa * sa;
  if (va <= 0)
    return false;
  double score[7][7];
  cv::Point at;
  double best = -2;
#if defined(__ARM_NEON) && !defined(__aarch64__)
  if (Step == 2) {
    // The seven horizontal displacements share the same patch. Gather
    // their moments in parallel, including the reverse consistency check.
    for (int v = 0; v < 7; ++v) {
      uint16x8_t sum{};
      uint32x4_t b0{}, b1{}, a0{}, a1{};
      for (int y = 0; y < 13; y += 2) {
        const auto *left = a.ptr<uint8_t>(p.y + y - 6) + p.x - 6;
        const auto *right = b.ptr<uint8_t>(target.y + y + v) + target.x;
        for (int x = 0; x < 13; x += 2) {
          // Last load ends at column 18 even at the image boundary.
          auto bytes = vld1_u8(right + std::min(x, 11));
          if (x == 12)
            bytes = vext_u8(bytes, bytes, 1);
          sum = vaddw_u8(sum, bytes);
          auto square = vmull_u8(bytes, bytes), product = vmull_u8(bytes, vdup_n_u8(left[x]));
          b0 = vaddw_u16(b0, vget_low_u16(square));
          b1 = vaddw_u16(b1, vget_high_u16(square));
          a0 = vaddw_u16(a0, vget_low_u16(product));
          a1 = vaddw_u16(a1, vget_high_u16(product));
        }
      }
      uint16_t sums[8];
      uint32_t squares[8], products[8];
      vst1q_u16(sums, sum);
      vst1q_u32(squares, b0); vst1q_u32(squares + 4, b1);
      vst1q_u32(products, a0); vst1q_u32(products + 4, a1);
      for (int u = 0; u < 7; ++u) {
        const int sb = sums[u], bb = squares[u], ab = products[u];
        const int vb = area * bb - sb * sb;
        const double ncc = vb > 0 ? (area * ab - sa * sb) / std::sqrt(double(va) * vb) : -1.;
        score[v][u] = ncc;
        if (ncc > best) {
          best = ncc;
          at = {u, v};
        }
      }
    }
  } else
#endif
  {
    for (int v = 0; v < 7; ++v)
      for (int u = 0; u < 7; ++u) {
        int sb = 0, bb = 0, ab = 0;
        for (int y = 0; y < 13; y += Step) {
          const auto *left = a.ptr<uint8_t>(p.y + y - 6) + p.x - 6;
          const auto *right = b.ptr<uint8_t>(target.y + y + v) + target.x + u;
          for (int x = 0; x < 13; x += Step) {
            sb += right[x];
            bb += right[x] * right[x];
            ab += left[x] * right[x];
          }
        }
        const int vb = area * bb - sb * sb;
        const double ncc = vb > 0 ? (area * ab - sa * sb) / std::sqrt(double(va) * vb) : -1.;
        score[v][u] = ncc;
        if (ncc > best) {
          best = ncc;
          at = {u, v};
        }
      }
  }
  if (!(best > .83) || at.x == 0 || at.y == 0 || at.x == 6 || at.y == 6)
    return false;
  auto offset = [&](int x, int y) {
    double l = score[at.y - y][at.x - x], r = score[at.y + y][at.x + x];
    const double curvature = l + r - 2 * best;
    return curvature < -1e-4 ? .5 * (l - r) / curvature : 0.;
  };
  q = P(prediction) + P(at.x - 3 + offset(1, 0), at.y - 3 + offset(0, 1));
  return true;
}

template<int Step = 1>
bool estimate(const cv::Mat &a, const cv::Mat &b, const std::vector<cv::Point2f> &corners,
              PaperLink &link, const H *prediction = nullptr, const cv::Point *seed = nullptr,
              bool verifyChain = false) {
  // Six reciprocal points are mandatory even with a strong prediction.
  if (corners.size() < 6)
    return false;
  cv::Point shift;
  if (seed)
    shift = *seed;
  else if (!prediction && !coarse(a, b, shift, Step == 2)) {
    // A paper edge can remove most of the contrast in the central strip.
    cv::Mat map;
    const cv::Rect field(6, 16, 46, 112);
    if (Step == 2)
      contactScores(b, a(field), map);
    else
      cv::matchTemplate(b, a(field), map, cv::TM_CCOEFF_NORMED);
    double best, second;
    cv::Point at;
    cv::minMaxLoc(map, nullptr, &best, nullptr, &at);
    map(cv::Rect(at.x - 2, at.y - 2, 5, 5) & cv::Rect(0, 0, map.cols, map.rows)).setTo(-2);
    cv::minMaxLoc(map, nullptr, &second);
    if (!(best >= .76 && best - second > .035))
      return false;
    shift = at - field.tl();
  }
  for (const auto &corner : corners) {
    cv::Point p = corner;
    if (p.x < 7 || p.x >= a.cols - 7 || p.y < 7 || p.y >= a.rows - 7)
      continue;
    P q, reverse;
    cv::Point predicted = prediction ? cv::Point(project(*prediction, p)) : p + shift;
    if (!patch<Step>(a, b, p, predicted, q))
      continue;
    cv::Point target = q;
    if (!patch<Step>(b, a, target, p, reverse) || cv::norm(reverse + q - P(target) - P(p)) > .55)
      continue;
    link.matches[link.count++] = {cv::Point2f(p), cv::Point2f(q)};
    if (link.count == link.matches.size())
      break;
  }
  // Fit a similarity with bounded outlier rejection. The paper solver
  // later refines these observations together, including non-adjacent links.
  for (int round = 0; round < 8; ++round) {
    if (link.count < 6)
      return false;
    P from, to, lo(a.cols, a.rows), hi;
    for (unsigned k = 0; k < link.count; ++k) {
      auto &m = link.matches[k];
      from += P(m.from);
      to += P(m.to);
      lo.x = std::min(lo.x, double(m.from.x));
      lo.y = std::min(lo.y, double(m.from.y));
      hi.x = std::max(hi.x, double(m.from.x));
      hi.y = std::max(hi.y, double(m.from.y));
    }
    if (hi.x - lo.x < 15 || hi.y - lo.y < 9)
      return false;
    from *= 1. / link.count;
    to *= 1. / link.count;
    double c = 0, s = 0, d = 0;
    for (unsigned k = 0; k < link.count; ++k) {
      const P x = P(link.matches[k].from) - from, y = P(link.matches[k].to) - to;
      c += x.dot(y);
      s += x.cross(y);
      d += x.dot(x);
    }
    c /= d;
    s /= d;
    // The two-step check covers twice the travel on a tilted page.
    // Preserve its independent fit and reject disagreement with the chain.
    if (!(std::abs(std::hypot(c, s) - 1.) < (verifyChain  ? .19
                                             : prediction ? .095
                                                          : .045)) ||
        std::abs(s) > (verifyChain  ? .24
                       : prediction ? .12
                                    : .065))
      return false;
    link.local = {c, -s, to.x - c * from.x + s * from.y, s, c, to.y - s * from.x - c * from.y, 0,
                  0, 1};
    if (hi.x - lo.x >= 20 && hi.y - lo.y >= 35 && link.count >= 9) {
      cv::Matx22d cov = cv::Matx22d::zeros(), cross = cv::Matx22d::zeros();
      for (unsigned k = 0; k < link.count; ++k) {
        P x = P(link.matches[k].from) - from, y = P(link.matches[k].to) - to;
        cov += cv::Matx22d(x.x * x.x, x.x * x.y, x.x * x.y, x.y * x.y);
        cross += cv::Matx22d(y.x * x.x, y.x * x.y, y.y * x.x, y.y * x.y);
      }
      if (cv::determinant(cov) > .02 * d * d) {
        const auto a = cross * cov.inv();
        if (cv::determinant(a) > 0 && cv::norm(a - cv::Matx22d(c, -s, s, c)) < .12) {
          const P t = to - P(a * cv::Vec2d(from.x, from.y));
          link.local = {a(0, 0), a(0, 1), t.x, a(1, 0), a(1, 1), t.y, 0, 0, 1};
        }
      }
    }
    unsigned good = 0;
    for (unsigned k = 0; k < link.count; ++k) {
      auto &m = link.matches[k];
      if (cv::norm(project(link.local, m.from) - P(m.to)) <= .85)
        link.matches[good++] = m;
    }
    if (good == link.count)
      return true;
    if (good * 3 < link.count * 2)
      return false;
    link.count = good;
  }
  return false;
}

// A row of repeated digits can take all 24 corners. Interleave three
// strips before matching to keep evidence at both ends of the seam.
void refineUpright(const cv::Mat &now, const cv::Mat &before, PaperLink &link) {
  const H m = link.local;
  std::vector<cv::Point2f> balanced;
  balanced.reserve(36);
  std::array<std::vector<cv::Point2f>, 3> rows;
  for (int band = 0; band < 3; ++band) {
    int start = band * now.rows / 3;
    cv::goodFeaturesToTrack(now.rowRange(start, start + now.rows / 3),
                            rows[band], 12, .018, 4);
  }
  for (unsigned rank = 0; rank < 12; ++rank)
    for (int band = 0; band < 3; ++band)
      if (rank < rows[band].size()) {
        auto p = rows[band][rank];
        balanced.emplace_back(p.x, p.y + band * (now.rows / 3));
      }
  PaperLink recovered;
  if (estimate(now, before, balanced, recovered, &m, nullptr, true) &&
      recovered.count >= 12 &&
      cv::norm(project(recovered.local, {40, 72}) - project(m, {40, 72})) < .9 &&
      supportsUprightStep(now.data, before.data, recovered.local))
    link = recovered;
  // Remove the measured scale before the second subpixel search.
  // The warp is only a thumbnail search aid. Transform every new
  // observation back to the original preceding image coordinates.
  cv::Mat rectified;
  cv::warpPerspective(before, rectified, link.local, now.size(),
                      cv::INTER_LINEAR | cv::WARP_INVERSE_MAP, cv::BORDER_REPLICATE);
  const H identity = H::eye();
  PaperLink residual;
  if (estimate(now, rectified, balanced, residual, &identity) && residual.count >= 12) {
    const H refined = link.local * residual.local;
    bool agrees = true;
    for (P p : {P(40, 20), P(40, 72), P(40, 124)})
      agrees &= cv::norm(project(refined, p) - project(link.local, p)) <= .85;
    if (agrees) {
      unsigned used = 0;
      for (unsigned i = 0; i < residual.count; ++i) {
        auto pair = residual.matches[i];
        const auto q = project(link.local, pair.to);
        if (q.x < 7 || q.x >= before.cols - 7 || q.y < 7 || q.y >= before.rows - 7)
          continue;
        pair.to = q;
        residual.matches[used++] = pair;
      }
      if (used >= 10 && supportsUprightStep(now.data, before.data, refined)) {
        residual.count = used;
        residual.local = refined;
        link = residual;
      }
    }
  }
}

// Three non-collinear measurements seed a bounded fit. Texture-only
// recovery needs a supermajority with tighter residuals than coarse seeds.
bool affineConsensus(const P *src, const P *dst, unsigned n, H &seed, int area, bool texture = false) {
  if (n < (texture ? 6u : 4u))
    return false;
  int support = 0;
  double lowest = 1e9;
  for (unsigned i = 0; i < n; ++i)
    for (unsigned j = i + 1; j < n; ++j)
      for (unsigned k = j + 1; k < n; ++k) {
        const P r = src[j] - src[i], t = src[k] - src[i];
        if (std::abs(r.cross(t)) < area)
          continue;
        const P u = dst[j] - dst[i], v = dst[k] - dst[i];
        const cv::Matx22d lin = cv::Matx22d(u.x, v.x, u.y, v.y) * cv::Matx22d(r.x, t.x, r.y, t.y).inv();
        if (cv::norm(lin - cv::Matx22d::eye()) > (texture ? .21 : .24))
          continue;
        const P off = dst[i] - P(lin * cv::Vec2d(src[i].x, src[i].y));
        H trial(lin(0, 0), lin(0, 1), off.x, lin(1, 0), lin(1, 1), off.y, 0, 0, 1);
        int agree = 0;
        double error = 0;
        for (unsigned l = 0; l < n; ++l) {
          const P d = project(trial, src[l]) - dst[l];
          if (d.dot(d) < (texture ? 1. : 3.)) {
            ++agree;
            error += d.dot(d);
          }
        }
        if (agree > support || (agree == support && error < lowest)) {
          support = agree;
          lowest = error;
          seed = trial;
        }
      }
  if (texture)
    return support >= 6 && support * 3 >= 2 * int(n);
  return support >= 4 && 2 * support > int(n);
}

// A fast stroke or a change of pitch can move different parts of the
// sheet outside the small corner search. Use widely spaced *measured*
// gradient offsets to seed it. Never use the affine prediction as a pose.
bool wideSeed(const cv::Mat &now, const cv::Mat &before, H &seed, bool upright = false, bool native = false) {
  cv::Mat a, b, scores;
  cv::Sobel(now, a, CV_32F, 1, 0);
  cv::Sobel(before, b, CV_32F, 1, 0);
  cv::Mat smallA, smallB;
  if (native) {
    // Signed Sobel responses in [-1020,1020] map to byte samples.
    // Tile votes only seed the subsequent bidirectional verification.
    a.convertTo(smallA, CV_8U, .125, 128);
    b.convertTo(smallB, CV_8U, .125, 128);
  }
  std::array<P, 20> src, dst;
  unsigned n = 0;
  for (int row = 0; row < (upright ? 5 : 3); ++row)
    for (int column = 0; column < 4; ++column) {
      const int x = upright ? 4 + column * 15 : 12 + column * 30;
      const int y = upright ? 6 + row * 28 : 12 + row * 34;
      const cv::Rect tile(x, y, upright ? 18 : 32, upright ? 20 : 26);
      if (cv::norm(a(tile), cv::NORM_L2SQR) < tile.area() * 100)
        continue;
      cv::Rect region = (upright ? cv::Rect(x - 12, y - 20, 68, 60)
                                 : cv::Rect(x - 6, y - 14, 102, 54)) & cv::Rect({}, a.size());
      if (native)
        contactScores(smallB(region), smallA(tile), scores);
      else
        cv::matchTemplate(b(region), a(tile), scores, cv::TM_CCOEFF_NORMED);
      cv::Point peak;
      double best, next;
      cv::minMaxLoc(scores, nullptr, &best, nullptr, &peak);
      if (best < .60)
        continue;
      scores(cv::Rect(peak.x - 3, peak.y - 3, 7, 7) & cv::Rect(0, 0, scores.cols, scores.rows))
          .setTo(-2);
      cv::minMaxLoc(scores, nullptr, &next);
      if (best - next < .065)
        continue;
      src[n] = P(x + (tile.width - 1) * .5, y + (tile.height - 1) * .5);
      dst[n] = src[n] + P(peak + region.tl() - tile.tl());
      ++n;
    }
  return affineConsensus(src.data(), dst.data(), n, seed, upright ? 600 : 900);
}

// A fast tilted pass changes apparent scale across the field. Bring
// the previous view into the locally measured basis before a bounded
// residual search. The sensor image and compositing are untouched.
bool rectifyStep(const cv::Mat &now, const cv::Mat &before, const H &motion, P velocity,
                 PaperLink &link) {
  if (!(velocity.x > 2 && velocity.x < 66 && std::abs(velocity.y) < 12))
    return false;
  const P centre(80, 60);
  const P prev = project(motion, centre) - centre;
  if (!(prev.x > 2))
    return false;
  double relative = velocity.x / prev.x;
  if (relative < .4 || relative > 2.5)
    return false;
  auto prediction = H::eye() + (motion - H::eye()) * relative;
  const P delta = velocity - (project(prediction, centre) - centre);
  prediction(0, 2) += delta.x;
  prediction(1, 2) += delta.y;
  cv::Mat aligned, a, b;
  cv::warpAffine(before, aligned, cv::Mat(prediction).rowRange(0, 2), now.size(),
                 cv::INTER_LINEAR | cv::WARP_INVERSE_MAP, cv::BORDER_REPLICATE);
  cv::Sobel(now, a, CV_32F, 1, 0);
  cv::Sobel(aligned, b, CV_32F, 1, 0);
  const int w = std::min(108, 128 - int(std::ceil(velocity.x)));
  auto measure = [&](int y, int h, P &offset) {
    const cv::Rect field(16, y, w, h);
    if (cv::norm(a(field), cv::NORM_L2SQR) < field.area() * 100)
      return false;
    cv::Mat scores;
    cv::matchTemplate(b(cv::Rect(2, y - 8, w + 28, h + 16)), a(field), scores, cv::TM_CCOEFF_NORMED);
    cv::Point peak;
    double best, next;
    cv::minMaxLoc(scores, nullptr, &best, nullptr, &peak);
    if (!(best > .72) || !peak.x || !peak.y || peak.x == 28 || peak.y == 16)
      return false;
    auto subpixel = [&](int x, int y) {
      const double l = scores.at<float>(peak - cv::Point(x, y));
      const double r = scores.at<float>(peak + cv::Point(x, y));
      const double curvature = l + r - 2 * best;
      return curvature < -1e-4 ? .5 * (l - r) / curvature : 0.;
    };
    offset = P(peak.x - 14 + subpixel(1, 0), peak.y - 8 + subpixel(0, 1));
    scores(cv::Rect(peak.x - 2, 0, 5, scores.rows) & cv::Rect(0, 0, scores.cols, scores.rows))
        .setTo(-2);
    cv::minMaxLoc(scores, nullptr, &next);
    return best - next > .10;
  };
  P shift, top, bottom;
  if (!measure(16, 88, shift) || !measure(16, 44, top) || !measure(60, 44, bottom) ||
      std::abs(top.x - bottom.x) > 1.5 || std::abs(top.y - bottom.y) > 3.0 ||
      cv::norm(shift - (top + bottom) * .5) > 1.6)
    return false;
  const P step = project(prediction, centre + shift) - centre;
  if (!(step.x > 0))
    return false;
  link.translation = true;
  link.local = H(1, 0, step.x, 0, 1, step.y, 0, 0, 1);
  link.count = 0;
  return true;
}

// Similar digits in different columns can agree on a few corners and
// even on the printed baseline. Check independent horizontal stroke edges
// before using such a weak link. Blank paper and thin rules cannot veto it.
bool contradictoryPrint(const cv::Mat &now, const cv::Mat &before, const H &map, bool longGap) {
  const P centre(40, now.rows * .5);
  const P motion = project(map, centre) - centre;
  if (motion.x < 2 || motion.x > 34 || std::abs(motion.y) > 24)
    return false;
  for (int half = 0; half < 2; ++half) {
    const int top = half ? now.rows / 2 : 6;
    const int bottom = half ? now.rows - 6 : now.rows / 2;
    double energy = 0, other[3]{}, product[3]{};
    int samples = 0;
    for (int y = top; y < bottom; y += 2) {
      const auto *row = now.ptr<uint8_t>(y);
      for (int x = 6; x < 74; x += 2) {
        const auto at = project(map, P(x, y));
        if (!(at.x >= 4 && at.x < 75 && at.y >= 3 && at.y < now.rows - 4))
          continue;
        const int ix = int(at.x), iy = int(at.y);
        const double u = at.x - ix, v = at.y - iy;
        const auto *a = before.ptr<uint8_t>(iy) + ix;
        const auto *b = before.ptr<uint8_t>(iy + 1) + ix;
        const double g = row[x + 1] - row[x - 1];
        energy += g * g;
        ++samples;
        for (int k = 0; k < 3; ++k) {
          const double f = (1 - v) * ((1 - u) * (a[k] - a[k - 2]) + u * (a[k + 1] - a[k - 1])) +
                           v * ((1 - u) * (b[k] - b[k - 2]) + u * (b[k + 1] - b[k - 1]));
          other[k] += f * f;
          product[k] += f * g;
        }
      }
    }
    // Both halves must independently contradict the proposed shift even
    // allowing a one-pixel horizontal residual for lens/scale error.
    // Require strong print in both views at the predicted location.
    // A weak neighbouring offset is neither support nor a veto.
    if (samples < 128 || std::min(energy, other[1]) < 900 * samples)
      return false;
    for (int k = 0; k < 3; ++k)
      if (other[k] > 0 && product[k] >= (longGap ? .8 : .58) * std::sqrt(energy * other[k]))
        return false;
  }
  return true;
}

// Parallel rules carry reliable motion across their edges even when the
// faint texture along them yields spurious corner matches. Search jointly
// for travel and perspective stretch on both halves of the overlap.
bool ruleProfile(const cv::Mat &now, const cv::Mat &before, P prior, PaperLink &link) {
  if (!(prior.x > 2 && prior.x < 42 && std::abs(prior.y) < 12))
    return false;
  const double slope = prior.y / prior.x;
  if (std::abs(slope) > .4)
    return false;
  const int end = std::min(139, 146 - int(std::ceil(prior.x)));
  double across = 0, along = 0;
  for (int y = 20; y < 100; y += 3) {
    const auto *a = now.ptr<uint8_t>(y), *b = now.ptr<uint8_t>(y - 2), *c = now.ptr<uint8_t>(y + 2);
    for (int x = 15; x < end; x += 2) {
      const int u = a[x + 2] - a[x - 2], v = c[x] - b[x];
      across += u * u;
      along += v * v;
    }
  }
  if (across < 30000 || along > across * .42)
    return false;
  // Six separated bands, each eight rows high. Compare signed edges,
  // so the two sides of a dark rule cannot be interchanged.
  using Row = std::array<float, 160>;
  struct Strip {
    Row a{}, b{};
  };
  std::array<Strip, 6> strips;
  auto profile = [](const cv::Mat &img, int y, Row &out) {
    for (int j = y; j < y + 8; j++) {
      const auto *p = img.ptr<uint8_t>(j);
      for (int x = 2; x < 158; ++x)
        out[x] += p[x + 2] - p[x - 2];
    }
  };
  for (int i = 0; i < 6; i++) {
    int y = 19 + i * 14;
    profile(now, y, strips[i].a);
    profile(before, y + int(std::lround(prior.y)), strips[i].b);
  }
  // Sample the same candidate on independent sets of rows. Rank without
  // the motion prior so periodic rulings cannot win by proximity alone.
  auto find = [&](int offset, double &travel) {
    constexpr int limit = 48;
    std::array<double, limit + 1> peaks{};
    for (int dx = 0; dx <= limit; dx++) {
      const int right = std::min(end, 147 - dx);
      // Trial stretches from -3% to +9% about the optical centre.
      // The search margins keep both interpolation taps within 2..157.
      for (int zoom = -2; zoom <= 6; zoom++) {
        double aa = 0, ab = 0, bb = 0;
        for (int x = 15; x < right; x++) {
          const double q = x + dx + (x - 80) * zoom * .015;
          const int k = int(q);
          for (int i = offset; i < offset + 3; i++) {
            const auto &r = strips[i];
            const double a = r.a[x], b = r.b[k] + (q - k) * (r.b[k + 1] - r.b[k]);
            aa += a * a;
            ab += a * b;
            bb += b * b;
          }
        }
        if (std::min(aa, bb) > 1e6)
          peaks[dx] = std::max(peaks[dx], ab / std::sqrt(aa * bb));
      }
    }
    int k = std::max_element(peaks.begin(), peaks.end()) - peaks.begin();
    if (!k || k == limit || peaks[k] < .77)
      return false;
    for (int i = 0; i <= limit; i++)
      if (std::abs(i - k) > 3 && peaks[i] > peaks[k] - .09)
        return false;
    double l = peaks[k - 1], r = peaks[k + 1], d = 2 * peaks[k] - l - r;
    if (d < .012)
      return false;
    travel = k + .5 * (r - l) / d;
    return true;
  };
  double top, bottom;
  if (!find(0, top) || !find(3, bottom) || std::abs(top - bottom) > 1.4)
    return false;
  const double step = (top + bottom) * .5;
  if (std::abs(step - prior.x) > std::max(4., prior.x * .36))
    return false;
  link.count = 0;
  link.translation = true;
  // The tangent is unobservable on parallel lines. Keep the last
  // two-dimensional direction only for this measured displacement.
  link.local = {1, 0, step, 0, 1, step * slope, 0, 0, 1};
  return true;
}

// Sparse paper between text and the last border may have no usable
// corners. Remove the fixed lamp field on unblurred thumbnails and
// require independently distinctive, bidirectional matches on the sheet.
// A contact sensor also has a strong stationary pattern. During
// reacquisition suppress zero-displacement peaks in both directions,
// limit ink contrast and require independent agreement across tiles.
// A zero travel hint denotes the first pair, without a velocity prior.
bool paperTexture(const cv::Mat &now, const cv::Mat &before, PaperLink &link, bool span = false,
                  const P *travel = nullptr, bool sampled = false) {
  const bool upright = now.rows == 144;
  if (now.cols != 80 || (!upright && now.rows != 60) || now.size() != before.size())
    return false;
  auto highpass = [upright, travel](const cv::Mat &gray) {
    cv::Mat gray32, residual;
    gray.convertTo(gray32, CV_32F);
    if (upright)
      cv::GaussianBlur(gray32, gray32, {3, 3}, .65);
    cv::GaussianBlur(gray32, residual, {7, 7}, 1.5);
    residual -= gray32;
    if (travel) {
      cv::max(residual, -4, residual);
      cv::min(residual, 4, residual);
    }
    return residual;
  };
  const auto a = highpass(now), b = highpass(before);
  cv::Mat ca, cb;
  if (sampled) {
    a.convertTo(ca, CV_8U, travel ? 30 : 3, 128);
    b.convertTo(cb, CV_8U, travel ? 30 : 3, 128);
  }
  struct Vote {
    cv::Point tile;
    P step;
    double score;
  };
  std::array<Vote, 20> votes{};
  int n = 0;
  cv::Mat scores, check;
  const cv::Rect bounds({}, a.size());
  const std::array<int, 4> rows =
      upright ? std::array<int, 4>{10, 42, 74, 106} : std::array<int, 4>{10, 20, 30, 38};
  for (int y : rows)
    for (int i = 0; i < 5; i++) {
      const int x = travel ? 2 + 12 * i : upright ? 5 + 12 * i : 10 + 10 * i;
      const cv::Rect tile(x, y, upright ? 20 : 15, upright ? 26 : 11);
      const int reach = upright ? (span ? 54 : 34) : 17;
      cv::Rect field = cv::Rect(x - 4, y - 8, tile.width + 4 + reach, tile.height + 16) & bounds;
      if (travel && travel->x > 0) {
        const int dx = int(std::lround(travel->x)), dy = int(std::lround(travel->y));
        const int radius = std::max(7, dx / 3);
        const int start = std::max(2, dx - radius);
        field = cv::Rect(x + start, y + dy - 6, tile.width + dx + radius - start, tile.height + 12) & bounds;
        if (field.width < tile.width + 3 || field.height < tile.height + 3)
          continue;
      }
      if (travel && travel->x == 0)
        field = cv::Rect(x + 2, y - 8, tile.width + reach - 2, tile.height + 16) & bounds;
      if (cv::norm(a(tile), cv::NORM_L2SQR) < tile.area() * (upright ? .14 : 2.))
        continue;
      if (sampled)
        contactScores(cb(field), ca(tile), scores, 2);
      else
        textureScores(b(field), a(tile), scores);
      cv::Point peak;
      double best, second;
      cv::minMaxLoc(scores, nullptr, &best, nullptr, &peak);
      if (best < (upright ? .29 : .40) || peak.x == 0 || peak.y == 0 || peak.x + 1 == scores.cols ||
          peak.y + 1 == scores.rows)
        continue;
      auto fraction = [&](cv::Point d) {
        double l = scores.at<float>(peak - d), r = scores.at<float>(peak + d);
        // Smooth paper grain produces a rounded correlation peak. Fit its
        // logarithm for subpixel travel when both neighbours are positive.
        if (upright && l > .02 && r > .02 && l <= best && r <= best) {
          const double left = std::log(best / l), right = std::log(best / r);
          if (left + right > 1e-4)
            return .5 * (left - right) / (left + right);
        }
        double curvature = 2 * best - l - r;
        return curvature > 1e-4 ? .5 * (r - l) / curvature : 0.;
      };
      const P offset(fraction({1, 0}), fraction({0, 1}));
      scores(cv::Rect(peak.x - 2, peak.y - 2, 5, 5) & cv::Rect({}, scores.size())).setTo(-2);
      cv::minMaxLoc(scores, nullptr, &second);
      if (best - second < .06)
        continue;
      const auto delta = field.tl() + peak - tile.tl();
      cv::Rect search = cv::Rect(x - 6, y - 6, tile.width + 12, tile.height + 12) & bounds;
      if (travel)
        search.width = std::min(search.width, tile.width + x + delta.x - 2 - search.x);
      if (sampled)
        contactScores(ca(search), cb(tile + delta), check, 2);
      else
        textureScores(a(search), b(tile + delta), check);
      cv::Point reverse;
      cv::minMaxLoc(check, nullptr, nullptr, nullptr, &reverse);
      if (reverse + search.tl() != tile.tl())
        continue;
      votes[n++] = {tile.tl(), P(delta) + offset, best};
    }
  unsigned support = 0;
  P step;
  for (int i = 0; i < n; ++i) {
    unsigned count = 0;
    double peakScore = 0;
    cv::Point lo(80, now.rows), hi;
    P sum;
    for (int j = 0; j < n; ++j) {
      if (cv::norm(votes[i].step - votes[j].step) > 1.55)
        continue;
      const auto p = votes[j].tile;
      lo.x = std::min(lo.x, p.x);
      lo.y = std::min(lo.y, p.y);
      hi.x = std::max(hi.x, p.x);
      hi.y = std::max(hi.y, p.y);
      ++count;
      peakScore = std::max(peakScore, votes[j].score);
      sum += votes[j].step;
    }
    if (travel && travel->x == 0 && (hi.x - lo.x < 12 || hi.y - lo.y < 32))
      continue;
    if (count > support && peakScore >= (upright ? .36 : .48) &&
        std::max(hi.x - lo.x, hi.y - lo.y) >= (upright ? 32 : 18)) {
      support = count;
      step = sum * (1. / count);
    }
  }
  if (support * 2 <= unsigned(n) ||
      (upright ? (support < 4 || step.x < .5 || std::abs(step.y) > 7)
               : (support < 3 || step.x < -2.5 || std::abs(step.x) < .5 || std::abs(step.y) > 4)))
    return false;
  if (travel && travel->x == 0 && support < 6)
    return false;
  if (travel && travel->x > 0 && cv::norm(step - *travel) > std::max(5., travel->x * .40))
    return false;
  link.translation = true;
  link.count = 0;
  const int scale = upright ? 1 : 2;
  link.local = H(1, 0, step.x * scale, 0, 1, step.y * scale, 0, 0, 1);
  return true;
}

// A full sheet can lose all ink except a pair of parallel borders.
// Search the unblurred paper grain independently of the coarse lamp vote.
// Use this only for otherwise rejected links and only as a new observation.
bool fieldGrain(const cv::Mat &now, const cv::Mat &before, PaperLink &link, bool vertical) {
  auto texture = [vertical](const cv::Mat &m) {
    cv::Mat light, result;
    // Subtract a column-local background first to suppress vertical rules.
    // The isotropic pass can still recover faint texture on plain paper.
    cv::GaussianBlur(m, light, {vertical ? 1 : 7, 7}, 1.5);
    const double weight = vertical ? 18 : 32;
    cv::addWeighted(m, weight, light, -weight, 128, result);
    return result;
  };
  const auto a = texture(now), b = texture(before);
  const cv::Rect bounds({}, a.size());
  cv::Mat scores;
  std::array<P, 42> src, dst;
  unsigned n = 0;
  for (int y : {4, 12, 20, 28, 36, 44})
    for (int x : {7, 13, 19, 25, 31, 37, 43}) {
      const cv::Rect tile(x, y, 14, 13);
      const auto area = cv::Rect(x + 1, y - 6, 48, 25) & bounds;
      cv::matchTemplate(b(area), a(tile), scores, cv::TM_CCOEFF_NORMED);
      cv::Point p;
      double peak, other;
      cv::minMaxLoc(scores, nullptr, &peak, nullptr, &p);
      if (peak < (vertical ? .42 : .33) || p.x == 0 || p.y == 0 || p.x + 1 == scores.cols || p.y + 1 == scores.rows)
        continue;
      auto sub = [&](cv::Point direction) {
        const double l = scores.at<float>(p - direction), r = scores.at<float>(p + direction);
        const double curvature = 2 * peak - l - r;
        return curvature > 1e-5 ? .5 * (r - l) / curvature : 0.;
      };
      const P offset(sub({1, 0}), sub({0, 1}));
      scores(cv::Rect(p.x - 2, p.y - 2, 5, 5) & cv::Rect({}, scores.size())).setTo(-2);
      cv::minMaxLoc(scores, nullptr, &other);
      if (peak - other < .045)
        continue;
      const auto delta = area.tl() + p - tile.tl();
      const auto back = cv::Rect(x - 4, y - 4, 22, 21) & bounds;
      cv::matchTemplate(a(back), b(tile + delta), scores, cv::TM_CCOEFF_NORMED);
      cv::minMaxLoc(scores, nullptr, nullptr, nullptr, &p);
      if (p + back.tl() != tile.tl())
        continue;
      src[n] = P(x + 6.5, y + 6.);
      dst[n] = src[n] + P(delta) + offset;
      ++n;
    }
  H model;
  if (!affineConsensus(src.data(), dst.data(), n, model, 132, true))
    return false;
  P shift = project(model, {40, 30}) - P(40, 30);
  if (!(shift.x > 2 && shift.x < 34 && std::abs(shift.y) < 6))
    return false;
  link.local = H(1, 0, shift.x * 2, 0, 1, shift.y * 2, 0, 0, 1);
  link.count = 0;
  link.translation = true;
  return true;
}

// Isolated letters and rules can have too few distributed corners for
// rotation. Search the broad overlapping gradient field for translation.
// A vertical rule alone cannot observe motion along the rule. Resolve this
// aperture only near an independently observed trajectory and require a
// distinct peak across the rule. Never add artificial corner observations.
bool trackRules(const cv::Mat &now, const cv::Mat &before, P prior, PaperLink &link) {
  if (!(prior.x > .35 && prior.x < 32 && std::abs(prior.y) < 12))
    return false;
  cv::Mat a, b, scores;
  cv::Sobel(now, a, CV_32F, 1, 0);
  cv::Sobel(before, b, CV_32F, 1, 0);
  constexpr int width = 112;
  const cv::Rect field(12, 12, width, 96);
  if (cv::norm(a(field), cv::NORM_L2SQR) < field.area() * 100)
    return false;
  cv::matchTemplate(b, a(field), scores, cv::TM_CCOEFF_NORMED);
  std::array<float, 160 - width + 1> column{};
  CV_Assert(scores.cols == int(column.size()));
  double best = -2;
  cv::Point peak;
  for (int y = 0; y < scores.rows; ++y)
    for (int x = 0; x < scores.cols; ++x) {
      const auto diff = P(x - field.x, y - field.y) - prior;
      auto &v = scores.at<float>(y, x);
      column[x] = std::max(column[x], v);
      v -= .002 * diff.x * diff.x + .006 * diff.y * diff.y;
      if (v > best) {
        best = v;
        peak = {x, y};
      }
    }
  if (best < .72 || peak.x <= field.x || peak.x + 1 >= scores.cols || peak.y == 0 ||
      peak.y + 1 >= scores.rows)
    return false;
  auto offset = [&](int dx, int dy) {
    const double l = scores.at<float>(peak - cv::Point(dx, dy));
    const double r = scores.at<float>(peak + cv::Point(dx, dy));
    return .5 * (l - r) / std::min(-1e-6, l + r - 2 * best);
  };
  P step = P(peak - field.tl()) + P(offset(1, 0), offset(0, 1));
  // A broad ridge has no tangential information. Search *along* the
  // previously observed scan direction; keep both components when the
  // image actually resolves the tangent.
  if (2 * best - scores.at<float>(peak + cv::Point(0, 1)) - scores.at<float>(peak - cv::Point(0, 1)) <
      .055) {
    const double slope = prior.y / prior.x;
    auto along = [&](int x) {
      const double y = field.y + slope * (x - field.x);
      if (!(y >= 0 && y < scores.rows - 1))
        return -2.;
      const int i = int(y);
      return (1 - (y - i)) * scores.at<float>(i, x) + (y - i) * scores.at<float>(i + 1, x);
    };
    int k = peak.x;
    for (int x = std::max(1, peak.x - 2); x <= std::min(scores.cols - 2, peak.x + 2); ++x)
      if (along(x) > along(k))
        k = x;
    const double l = along(k - 1), m = along(k), r = along(k + 1);
    if (m < .72 || m < l || m < r || 2 * m - l - r < .01)
      return false;
    step.x = k - field.x + .5 * (r - l) / (2 * m - l - r);
    step.y = step.x * slope;
  }
  // Check competing column peaks before applying the trajectory prior:
  // a repeated grid must not become unique just because it is nearby.
  for (int x = 0; x < scores.cols; ++x)
    if (std::abs(x - peak.x) > 2 && column[x] > column[peak.x] - .08)
      return false;
  link.count = 0;
  link.translation = true;
  link.local = {1, 0, step.x, 0, 1, step.y, 0, 0, 1};
  return true;
}
// Highly parallel edges can yield many mutually consistent corners with
// the wrong vertical displacement. Test the shared field, excluding ink
// that is only just entering the advancing edge.
bool parallelInk(const cv::Mat &a, double dx) {
  if (!(dx > 0 && dx < 48))
    return false;
  double xx = 0, xy = 0, yy = 0;
  const int end = a.cols - 3 - int(std::ceil(dx));
  for (int y = 10; y < a.rows - 10; y += 3) {
    const auto *line = a.ptr<uint8_t>(y), *up = a.ptr<uint8_t>(y - 1), *down = a.ptr<uint8_t>(y + 1);
    for (int x = 3; x < end; ++x) {
      int u = line[x + 1] - line[x - 1], v = down[x] - up[x];
      xx += u * u;
      xy += u * v;
      yy += v * v;
    }
  }
  return xx > 60000 && yy < .25 * xx && xx * yy - xy * xy < .06 * xx * xx;
}

// A vertical border gives one component of travel. Measure along the last
// reliable 2D heading in two independent bands, checking every plausible
// horizontal lag so a repeated rule cannot be picked by proximity alone.
bool uprightRules(const cv::Mat &a, const cv::Mat &b, P prior, PaperLink &link) {
  if (!(prior.x > 1 && prior.x < 48 && std::abs(prior.y) < prior.x * .40))
    return false;
  CV_Assert(a.size() == cv::Size(80, 144) && b.size() == a.size());
  const double slope = prior.y / prior.x;
  using Scores = std::array<double, 51>;
  const int limit = prior.x >= 33 ? 50 : 36;
  auto solve = [&](int first, double &result, Scores &scores) {
    for (int d = 0; d <= limit; d++) {
      int dy = int(std::lround(d * slope));
      double aa = 0, ab = 0, bb = 0;
      for (int y = first; y < first + 51; y += 4) {
        const auto *p = a.ptr<uint8_t>(y);
        const auto *q = b.ptr<uint8_t>(y + dy) + d;
        for (int x = 1; x < 79 - d; x++) {
          int l = p[x + 1] - p[x - 1], r = q[x + 1] - q[x - 1];
          aa += l * l;
          ab += l * r;
          bb += r * r;
        }
      }
      if (std::min(aa, bb) > 60000)
        scores[d] = ab / std::sqrt(aa * bb);
    }
    const int k = std::max_element(scores.begin(), scores.end()) - scores.begin();
    if (!k || k == limit || scores[k] < .84)
      return false;

    double l = scores[k - 1], r = scores[k + 1], curvature = 2 * scores[k] - l - r;
    if (curvature < .04)
      return false;
    result = k + .5 * (r - l) / curvature;
    return true;
  };
  double top, bottom;
  Scores upper{}, lower{};
  if (!solve(limit == 50 ? 21 : 16, top, upper) || !solve(limit == 50 ? 73 : 77, bottom, lower) ||
      std::abs(top - bottom) > .8)
    return false;
  const int k = int(std::lround((top + bottom) * .5));
  for (int i = 0; i <= limit; i++)
    if (std::abs(i - k) > 2 && upper[i] + lower[i] > upper[k] + lower[k] - .16)
      return false;
  double dx = (top + bottom) * .5;
  if (std::abs(dx - prior.x) > std::max(2., prior.x * .28))
    return false;
  link.local = H(1, 0, dx, 0, 1, dx * slope, 0, 0, 1);
  link.count = 0;
  link.translation = true;
  return true;
}

// Shi-Tomasi for the upright 80x144 contact field. Accumulate the Sobel
// tensor in three rolling rows, avoiding five full float planes and
// general-purpose filters on a single-core target.
void contactCorners(const cv::Mat &a, std::vector<cv::Point2f> &points) {
  CV_Assert(a.size() == cv::Size(80, 144) && a.type() == CV_8U);
  struct Moments { int xx[80], yy[80], xy[80]; };
  Moments ring[3]{}, column{};
  cv::Mat response(a.size(), CV_32F, cv::Scalar(0));
  float peak = 0;
  for (int y = 0; y < a.rows; ++y) {
    const auto *lo = a.ptr<uint8_t>(std::abs(y - 1));
    const auto *mid = a.ptr<uint8_t>(y);
    const auto *hi = a.ptr<uint8_t>(y + 1 < a.rows ? y + 1 : y - 1);
    auto &last = ring[y % 3];
    auto scalar = [&](int x, int l, int r) {
      const int u = lo[r] - lo[l] + 2 * (mid[r] - mid[l]) + hi[r] - hi[l];
      const int v = hi[l] - lo[l] + 2 * (hi[x] - lo[x]) + hi[r] - lo[r];
      column.xx[x] += u * u - last.xx[x];
      column.yy[x] += v * v - last.yy[x];
      column.xy[x] += u * v - last.xy[x];
      last.xx[x] = u * u;
      last.yy[x] = v * v;
      last.xy[x] = u * v;
    };
    scalar(0, 1, 1);
    int x = 1;
#if defined(__ARM_NEON) && !defined(__aarch64__)
    // Eight interior columns per load. The Sobel differences fit in
    // signed 16 bits; widen the products before adding the rolling sums.
    for (; x + 8 < a.cols; x += 8) {
      const auto diff = [](const uint8_t *a, const uint8_t *b) {
        return vreinterpretq_s16_u16(vsubl_u8(vld1_u8(a), vld1_u8(b)));
      };
      const auto tl = diff(hi + x + 1, lo + x - 1);
      const auto tr = diff(hi + x - 1, lo + x + 1);
      const auto u = vaddq_s16(vsubq_s16(tl, tr), vshlq_n_s16(diff(mid+x+1, mid+x-1), 1));
      const auto v = vaddq_s16(vaddq_s16(tl, tr), vshlq_n_s16(diff(hi+x, lo+x), 1));
      const auto update = [](int *sum, int *old, int32x4_t next) {
        vst1q_s32(sum, vaddq_s32(vld1q_s32(sum), vsubq_s32(next, vld1q_s32(old))));
        vst1q_s32(old, next);
      };
      const auto product = [&](int *sum, int *old, int16x8_t a, int16x8_t b) {
        update(sum + x, old + x, vmull_s16(vget_low_s16(a), vget_low_s16(b)));
        update(sum + x + 4, old + x + 4, vmull_s16(vget_high_s16(a), vget_high_s16(b)));
      };
      product(column.xx, last.xx, u, u);
      product(column.yy, last.yy, v, v);
      product(column.xy, last.xy, u, v);
    }
#endif
    for (; x < a.cols - 1; ++x)
      scalar(x, x-1, x+1);
    scalar(a.cols - 1, a.cols - 2, a.cols - 2);
    if (y < 2)
      continue;
    auto *row = response.ptr<float>(y - 1);
    for (int x = 1; x < 79; ++x) {
      const auto sum = [x](const int *p) { return p[x-1] + p[x] + p[x+1]; };
      const float xx = sum(column.xx), yy = sum(column.yy), xy = sum(column.xy);
      // Twice the smaller diagonal bounds the corner response. The
      // admission threshold can only rise as more rows are visited.
      if (2 * std::min(xx, yy) + 4 < .025f * peak)
        continue;
      row[x] = (xx + yy) - std::sqrt((xx - yy) * (xx - yy) + 4 * xy * xy);
      peak = std::max(peak, row[x]);
    }
  }
  std::vector<int> maxima;
  const auto *scores = response.ptr<float>();
  for (int y = 1; y < 143; ++y)
    for (int k = y * 80 + 1; k < y * 80 + 79; ++k) {
      float v = scores[k];
      if (v > .025f * peak && v >= scores[k-1] && v >= scores[k+1] &&
          v >= scores[k-81] && v >= scores[k-80] && v >= scores[k-79] &&
          v >= scores[k+79] && v >= scores[k+80] && v >= scores[k+81])
        maxima.push_back(k);
    }
  std::sort(maxima.begin(), maxima.end(), [&](int a, int b) {
    return scores[a] == scores[b] ? a > b : scores[a] > scores[b];
  });
  for (int k : maxima) {
    const cv::Point2f p(k % 80, k / 80);
    if (std::none_of(points.begin(), points.end(), [&](cv::Point2f q) { return (p-q).dot(p-q) < 25; }))
      points.push_back(p);
    if (points.size() == 48)
      break;
  }
}

// Rotated sensors use an upright 80x144 view. Near a space between
// words the only usable ink can lie on one side of the overlap. Search
// both directions and recheck the actual common region, never the gap.
bool uprightStep(const cv::Mat &now, const cv::Mat &before, PaperLink &link, bool wide, bool native,
                 double span = 0, bool finer = false) {
  constexpr int margin = 12;
  auto measure = [&](const cv::Mat &a, const cv::Mat &b, int sign, int width, P &step) {
    const cv::Rect patch(sign > 0 ? 2 : a.cols - width - 2, margin, width, a.rows - 2 * margin);
    const auto part = a(patch);
    cv::Scalar mean, sd;
    cv::meanStdDev(part, mean, sd);
    if (sd[0] < 4)
      return false;
    cv::Mat scores;
    if (native)
      contactScores(b, part, scores, finer ? 2 : wide ? 3 : 4);
    else
      cv::matchTemplate(b, part, scores, cv::TM_CCOEFF_NORMED);
    cv::Point at;
    double best, next;
    cv::minMaxLoc(scores, nullptr, &best, nullptr, &at);
    if (best < .85 || !at.x || at.x + 1 == scores.cols)
      return false;
    auto offset = [&](int dx, int dy) {
      double l = scores.at<float>(at.y - dy, at.x - dx), r = scores.at<float>(at.y + dy, at.x + dx);
      double d = 2 * best - l - r;
      return d > 1e-5 ? .5 * (r - l) / d : 0.;
    };
    const auto delta = at - patch.tl();
    const double tx = delta.x + offset(1, 0);
    const double ty = !at.y || at.y + 1 == scores.rows ? delta.y : delta.y + offset(0, 1);
    scores(cv::Rect(at.x - 2, at.y - 2, 5, 5) & cv::Rect({}, scores.size())).setTo(-2);
    cv::minMaxLoc(scores, nullptr, &next);
    if (best - next > .05 && std::abs(ty) < margin) {
      step = sign * P(tx, ty);
      return true;
    }
    return false;
  };
  P front, back;
  for (int width : {54, 38, 24}) {
    // A peak must be interior and within 1.35 of the two-step chain.
    // Skip only templates whose entire displacement range is outside it.
    if (native && wide && span > now.cols - width)
      continue;
    if (width == 24 && !wide)
      break;
    bool pos = measure(now, before, 1, width, front), neg = measure(before, now, -1, width, back);
    if (!pos && !neg)
      continue;
    const int common = now.cols - 6 - int(std::ceil(pos ? front.x : back.x));
    if (common < (wide ? 22 : 32) || common > 74)
      continue;
    if (!pos)
      pos = measure(now, before, 1, common, front);
    if (!neg)
      neg = measure(before, now, -1, common, back);
    if (!pos || !neg || cv::norm(front - back) > 1.3)
      continue;
    P d = (front + back) * .5;
    if (d.x < .4)
      return false;
    link.count = 0;
    link.translation = true;
    link.local = H(1, 0, d.x, 0, 1, d.y, 0, 0, 1);
    return true;
  }
  return false;
}

// Native contact frames have a smooth lamp gradient even on blank paper.
// Test local curvature in the shared interior; a line or printed stroke
// must not be interpreted as a featureless interval.
bool shadedBlank(const cv::Mat &view) {
  unsigned strong = 0;
  int64_t energy = 0;
  int count = 0;
  for (int y = 2; y < view.rows - 2; ++y) {
    auto p = view.ptr<uint8_t>(y);
    for (int x = 2; x < view.cols - 2; ++x) {
      int xx = 2 * p[x] - p[x - 2] - p[x + 2];
      int yy = 2 * p[x] - view.ptr<uint8_t>(y - 2)[x] - view.ptr<uint8_t>(y + 2)[x];
      if (std::max(std::abs(xx), std::abs(yy)) > 32 && ++strong >= 8)
        return false;
      energy += xx * xx + yy * yy;
      ++count;
    }
  }
  return count > 0 && energy < count * 64;
}

// Only consider a blank overlap with distinct content on both outer
// sides. Exclude the two-pixel rim from the native curvature measurement.
bool whiteOverlap(const cv::Mat &now, const cv::Mat &before, P step, bool native) {
  if (!(step.x >= 2 && step.x <= 27 && std::abs(step.y) < 8))
    return false;
  int shift = int(std::ceil(step.x)) + 1;
  // The full field includes the stationary rail on the left. It cannot
  // qualify as outgoing ink or as a texture in the overlap.
  if (now.rows == 60) {
    constexpr int rail = 7;
    if (shift < rail + 6)
      return false;
    auto clean = [](const cv::Mat &m) {
      const double level = cv::mean(m)[0];
      return level >= 36 && level < 249 && shadedBlank(m);
    };
    const auto a = now.rowRange(8, 52), b = before.rowRange(8, 52);
    return clean(a.colRange(rail, 80 - shift)) && clean(b.colRange(shift, 80)) &&
           !shadedBlank(a.colRange(80 - shift, 80)) && !shadedBlank(b.colRange(rail, shift));
  }
  auto flat = [&](const cv::Mat &frame, int left, int outer) {
    cv::Scalar mean, sd;
    const cv::Rect inside(left, 2, 80 - shift, 140);
    cv::meanStdDev(frame(inside), mean, sd);
    if (mean[0] < 36 || mean[0] > 249)
      return false;
    const auto outside = frame(cv::Rect(outer, 2, shift, 140));
    cv::Scalar edge, contrast;
    cv::meanStdDev(outside, edge, contrast);
    if (contrast[0] <= 9)
      return false;
    if (sd[0] <= 5.5)
      return true;
    return native && sd[0] < 32 && outside.cols > 4 && !shadedBlank(outside) &&
           shadedBlank(frame(inside).colRange(2, inside.width - 2));
  };
  return flat(now, 0, 80 - shift) && flat(before, shift, 0);
}

// Near a blank interval the last stroke may be confined to the outermost
// columns. Compare only the actual shared support at each candidate lag.
bool edgeInk(const cv::Mat &a, const cv::Mat &b, P expected, bool stable, PaperLink &link,
             double &ruleTravel) {
  if (!(expected.x > 1 && expected.x < 34 && std::abs(expected.y) < 9))
    return false;
  auto ink = [](const cv::Mat &m) {
    penchat_scan::PaperHistogram histogram;
    for (int y = 0; y < m.rows; y += 4)
      for (int x = 0; x < m.cols; x += 4)
        histogram.add(m.ptr<uint8_t>(y)[x]);
    cv::Mat contrast;
    cv::subtract(cv::Scalar(histogram.percentile(75) - 10), m, contrast);
    return contrast;
  };
  auto left = ink(a), right = ink(b);
  const int x0 = int(std::lround(expected.x)), y0 = int(std::lround(expected.y));
  double scores[11][13] = {}, best = 0;
  int peakX = 0, peakY = 0;
  for (int i = 0; i < 13; ++i) {
    const int dx = x0 + i - 6;
    if (dx < 0 || dx >= 40)
      continue;
    for (int j = 0; j < 11; ++j) {
      int dy = y0 + j - 5;
      double aa = 0, bb = 0, ab = 0;
      for (int y = std::max(0, -dy); y < a.rows - std::max(0, dy); ++y) {
        const auto *u = left.ptr<uint8_t>(y), *v = right.ptr<uint8_t>(y + dy) + dx;
        unsigned sa = 0, sb = 0, s = 0;
        for (int x = 0; x < a.cols - dx; ++x) {
          sa += u[x] * u[x];
          sb += v[x] * v[x];
          s += u[x] * v[x];
        }
        aa += sa;
        bb += sb;
        ab += s;
      }
      if (std::min(aa, bb) < 20000)
        continue;
      scores[j][i] = 2 * ab / (aa + bb);
      if (scores[j][i] > best) {
        best = scores[j][i];
        peakX = i;
        peakY = j;
      }
    }
  }
  if (best < .75 || !peakX || peakX == 12)
    return false;
  bool aperture = std::abs(peakY - 5) > 3;
  for (int j = 0; j < 11; ++j)
    for (int i = 0; i < 13; ++i) {
      if (scores[j][i] <= best - .03)
        continue;
      if (std::abs(peakX - i) > 2)
        return false;
      if (std::abs(peakY - j) > 2)
        aperture = true;
    }
  if (aperture) {
    // A rule entering at a corner can be visible in only one band.
    // Trust its normal component only after a stable motion history.
    if (!stable || std::abs(peakX - 6) > 1 || std::abs(expected.y) > .4 * expected.x)
      return false;
    peakY = 5;
    peakX = std::max_element(scores[5] + 5, scores[5] + 8) - scores[5];
    best = scores[peakY][peakX];
    if (best < .85 || best <= scores[peakY][peakX - 1] || best <= scores[peakY][peakX + 1])
      return false;
    for (int i = 0; i < 13; i++)
      if (std::abs(peakX - i) > 2 && scores[peakY][i] > best - .11)
        return false;
  }
  auto offset = [&](int x, int y) {
    double l = scores[peakY - y][peakX - x], r = scores[peakY + y][peakX + x];
    double d = 2 * best - l - r;
    return d > 1e-5 ? .5 * (r - l) / d : 0.;
  };
  const double dx = x0 + peakX - 6 + offset(1, 0);
  P step(dx, aperture ? dx * expected.y / expected.x : y0 + peakY - 5 + offset(0, 1));
  if (step.x < .5 || cv::norm(step - expected) > std::max(2., .28 * expected.x))
    return false;
  if (aperture)
    ruleTravel = step.x;
  link.count = 0;
  link.translation = true;
  link.local = H(1, 0, step.x, 0, 1, step.y, 0, 0, 1);
  return true;
}

// Separate moving paper from lamp falloff and the fixed vertical sensor
// pattern. Limit the contribution of a solid rule against faint fibres.
cv::Mat contactTexture(const cv::Mat &gray) {
  cv::Mat g, low, residual, column;
  gray.convertTo(g, CV_32F);
  cv::GaussianBlur(g, g, {5, 5}, .75);
  cv::blur(g, low, {5, 5});
  residual = g - low;
  cv::blur(residual, column, {1, 13});
  residual -= column;
  cv::max(residual, -3, residual);
  cv::min(residual, 3, residual);
  return residual;
}

// A dark field with clipped highlights can lock on to the stationary
// lamp reflection. Require evidence in both views before excluding it.
bool strongReflection(const cv::Mat &image) {
  int dark = 0, white = 0, count = 0;
  for (int y = 0; y < image.rows; y += 2) {
    const auto *row = image.ptr<uint8_t>(y);
    for (int x = 0; x < image.cols; x += 2) {
      dark += row[x] < 20;
      white += row[x] > 245;
      ++count;
    }
  }
  return dark > count / 4 && white * 200 > count;
}

// Fast, oblique passes can move the top and bottom of the contact field
// by different amounts. Recover the centre from measured tile pairs.
// Leave the perspective and rotation fit to the shared window solver.
bool contactFlow(const cv::Mat &now, const cv::Mat &before, const P *prediction, P &step,
                 bool span = false, bool glare = false) {
  CV_Assert(now.cols == 80 && (now.rows == 144 || now.rows == 60) && before.size() == now.size());
  const bool full = now.rows == 60;
  auto a = contactTexture(now), b = contactTexture(before);
  const cv::Rect bounds({}, a.size());
  cv::Mat qa, qb, scores;
  if (prediction) {
    a.convertTo(qa, CV_8U, 40, 128);
    b.convertTo(qb, CV_8U, 40, 128);
  }
  // Without a recent velocity, search the larger area at full density.
  const int x0 = prediction ? int(std::lround(prediction->x)) - 7 : -11;
  const int y0 = prediction ? int(std::lround(prediction->y)) - 7 : -19;
  const int reach = prediction ? 14 : 38;
  std::array<P, 30> src, dst;
  unsigned n = 0;
  const std::array<int, 6> rows = full ? std::array<int, 6>{3, 11, 19, 27, 35, 43}
                                       : std::array<int, 6>{8, 30, 52, 74, 96, 114};
  for (int y : rows)
    for (int x : {2, 14, 26, 38, 50}) {
      const cv::Rect tile(x, y, 20, full ? 14 : 26);
      const auto field = cv::Rect(x + x0, y + y0, tile.width + reach, tile.height + reach) & bounds;
      if (field.width < tile.width + 2 || field.height < tile.height + 2 ||
          cv::norm(a(tile), cv::NORM_L2SQR) < 65)
        continue;
      if (prediction)
        contactScores(qb(field), qa(tile), scores, 2);
      else
        textureScores(b(field), a(tile), scores);
      double best, second;
      cv::Point peak;
      cv::minMaxLoc(scores, nullptr, &best, nullptr, &peak);
      if (best < (full ? .40 : .30) || peak.x < 1 || peak.x >= scores.cols - 1 ||
          peak.y < 1 || peak.y >= scores.rows - 1)
        continue;
      auto refine = [&](cv::Point d) {
        double l = scores.at<float>(peak - d), r = scores.at<float>(peak + d);
        double curvature = 2 * best - l - r;
        return curvature > 1e-5 ? .5 * (r - l) / curvature : 0.;
      };
      const auto delta = peak + field.tl() - tile.tl();
      const P offset = P(delta) + P(refine({1, 0}), refine({0, 1}));
      scores(cv::Rect(peak.x - 2, peak.y - 2, 5, 5) & cv::Rect({}, scores.size())).setTo(-2);
      cv::minMaxLoc(scores, nullptr, &second);
      if (best - second < .05)
        continue;
      const auto back = cv::Rect(x - 4, y - 4, tile.width + 8, tile.height + 8) & bounds;
      if (prediction)
        contactScores(qa(back), qb(tile + delta), scores, 2);
      else
        textureScores(a(back), b(tile + delta), scores);
      cv::minMaxLoc(scores, nullptr, nullptr, nullptr, &peak);
      if (peak + back.tl() != tile.tl())
        continue;
      if (glare && offset.x < 1.25)
        continue;
      src[n] = P(x + (tile.width - 1) * .5, y + (tile.height - 1) * .5);
      dst[n] = src[n] + offset;
      ++n;
    }
  H model;
  if (!affineConsensus(src.data(), dst.data(), n, model, full ? 210 : 420, true))
    return false;
  const P centre(now.cols * .5, now.rows * .5);
  step = project(model, centre) - centre;
  return std::abs(step.y) < (full ? (span ? 20 : 11) : (span ? 34 : 18)) && std::abs(step.x) < (span ? 42 : 34) &&
         (!prediction || cv::norm(step - *prediction) < 6);
}

unsigned chainVotes(const H &chain, const PaperLink &skip) {
  unsigned agree = 0;
  for (unsigned k = 0; k < skip.count; ++k) {
    const auto &match = skip.matches[k];
    agree += cv::norm(project(chain, match.from) - P(match.to)) <= 1.3;
  }
  return agree;
}

// A table corner or a partial letter may not supply enough distinct
// corners. Register signed horizontal and vertical edges independently
// inside the actual overlap. The predicted transform only centres the
// search, including foreshortening on a tilted page.
bool edgeResidual(const cv::Mat &now, const cv::Mat &before, const H &hint, P &residual) {
  const P centre(40, 72);
  const P shift = project(hint, centre) - centre;
  if (!(shift.x > 5 && shift.x < 51 && std::abs(shift.y) < 15))
    return false;
  constexpr int radius = 5, width = radius * 2 + 1;
  struct Score { int xx = 0, yy = 0, xy = 0; };
  Score scores[2][width][width]{};
  int count[2]{};
  double xx = 0, yy = 0, xy = 0;
  auto grad = [](const uint8_t *v, int d) {
    return std::max(-60, std::min(60, int(v[d]) - v[-d]));
  };
  for (int y = 3; y < now.rows - 3; y += 2) {
    const auto *row = now.ptr<uint8_t>(y);
    for (int x = 2; x < now.cols - 2; x += 2) {
      const auto p = row + x;
      const int gx = grad(p, 1), gy = grad(p, int(now.step));
      if (std::max(std::abs(gx), std::abs(gy)) < 22)
        continue;
      const P mapped = project(hint, P(x, y));
      if (!(mapped.x >= radius + 2 && mapped.x < before.cols - radius - 2 &&
            mapped.y >= radius + 2 && mapped.y < before.rows - radius - 2))
        continue;
      xx += gx * gx;
      yy += gy * gy;
      xy += gx * gy;
      const int u = cvRound(mapped.x), v = cvRound(mapped.y);
      for (int axis = 0; axis < 2; ++axis) {
        const int g = axis ? gy : gx;
        if (std::abs(g) < 22 || std::abs(g) < std::abs(axis ? gx : gy))
          continue;
        ++count[axis];
        const int stride = axis ? int(before.step) : 1;
        for (int j = 0; j < width; ++j) {
          const auto *q = before.ptr<uint8_t>(v + j - radius) + u - radius;
          for (int i = 0; i < width; ++i) {
            const int h = grad(q + i, stride);
            auto &s = scores[axis][j][i];
            s.xx += g * g;
            s.yy += h * h;
            s.xy += g * h;
          }
        }
      }
    }
  }
  if (count[0] < 7 || count[1] < 7 || xy * xy > .80 * xx * yy)
    return false;
  auto score = [&](int a, int x, int y) {
    const auto &s = scores[a][y][x];
    return 2. * s.xy / (s.xx + s.yy);
  };
  auto combined = [&](int x, int y) { return score(0, x, y) + score(1, x, y); };
  int x = 0, y = 0;
  for (int j = 0; j < width; ++j)
    for (int i = 0; i < width; ++i)
      if (combined(i, j) > combined(x, y)) {
        x = i;
        y = j;
      }
  if (!x || !y || x == width - 1 || y == width - 1 ||
      std::min(score(0, x, y), score(1, x, y)) < .68)
    return false;
  for (int j = 0; j < width; ++j)
    for (int i = 0; i < width; ++i)
      if ((std::abs(i - x) > 2 || std::abs(j - y) > 2) && combined(i, j) > combined(x, y) - .14)
        return false;
  auto delta = [&](int dx, int dy) {
    double left = combined(x - dx, y - dy), right = combined(x + dx, y + dy);
    double curve = 2 * combined(x, y) - left - right;
    return curve > 1e-5 ? .5 * (right - left) / curve : 0.;
  };
  residual = P(x - radius + delta(1, 0), y - radius + delta(0, 1));
  return true;
}

// The chain only centres the tile search. Its motion must agree with
// an independent measurement of the two endpoints.
// Verify two already measured rule steps against the outer frames. A
// vertical line constrains travel across the line only. It may corroborate
// the chain, but never supplies an extra point or an along-line correction.
bool confirmRuleSpan(const cv::Mat &now, const cv::Mat &older, P step) {
  if (!(step.x > 4 && step.x < 39 && std::abs(step.y) < 7))
    return false;
  const bool full = now.rows == 60;
  CV_Assert(now.cols == 80 && (full || now.rows == 144) && older.size() == now.size());
  const int margin = full ? 8 : 2;
  const int dy = int(std::lround(step.y));
  double centres[2]{};
  std::array<double, 45> joint{};
  for (int band = 0; band < 2; ++band) {
    const int first = (band ? now.rows / 2 : 0) + (full ? 9 : 14);
    const int end = (band + 1) * now.rows / 2 - (full ? 8 : 14);
    std::array<int, 80> a{}, b{};
    for (int y = first; y < end; y += 2) {
      auto p = now.ptr<uint8_t>(y), q = older.ptr<uint8_t>(y + dy);
      for (int x = margin; x < 80 - margin; ++x) {
        a[x] += p[x + 1] - p[x - 1];
        b[x] += q[x + 1] - q[x - 1];
      }
    }
    std::array<double, 45> peaks{};
    // Only the full field has perspective-dependent pitch. Test centred
    // stretches without changing the transform used for rendering.
    const int stretch = full ? 10 : 0;
    for (int d = 0; d < int(peaks.size()); ++d) {
      for (int k = -stretch; k <= stretch; ++k) {
        double aa = 0, ab = 0, bb = 0;
        int firstEdge = -1, support = 0;
        for (int x = margin; x < 80 - margin; ++x) {
          const double pos = x + d + (x - 39.5) * (.025 * k);
          if (pos < margin || pos >= 79 - margin)
            continue;
          const int i = int(pos);
          const double other = b[i] + (pos - i) * (b[i + 1] - b[i]);
          if (full && a[x] * other > 10000) {
            if (firstEdge < 0)
              firstEdge = x;
            support = x - firstEdge;
          }
          aa += a[x] * a[x];
          bb += other * other;
          ab += a[x] * other;
        }
        // A shorter overlap may score well by matching only one of
        // several repeated bars. Demand two separate edges when fitting scale.
        if (full && support < 9)
          continue;
        if (std::min(aa, bb) > (full ? 60000 : 160000))
          peaks[d] = std::max(peaks[d], ab / std::sqrt(aa * bb));
      }
    }
    const int k = std::max_element(peaks.begin(), peaks.end()) - peaks.begin();
    if (!k || k + 1 == int(peaks.size()) || peaks[k] < (full ? .81 : .72))
      return false;
    // Compare the competing pitch across both bands. A repeated
    // pattern must not win solely because it is near the prediction.
    for (int d = 0; d < int(peaks.size()); ++d)
      joint[d] += peaks[d];
    const double l = peaks[k - 1], r = peaks[k + 1], curvature = 2 * peaks[k] - l - r;
    if (curvature < .04)
      return false;
    centres[band] = k + .5 * (r - l) / curvature;
    if (std::abs(centres[band] - step.x) > (full ? 2. : 1.3))
      return false;
  }
  const int peak = std::lround((centres[0] + centres[1]) * .5);
  for (int d = 0; d < int(joint.size()); ++d)
    if (std::abs(peak - d) > 2 && joint[d] > joint[peak] - .14)
      return false;
  return std::abs(centres[0] - centres[1]) < 1.;
}

bool confirmContactSpan(const cv::Mat &now, const cv::Mat &older, P step) {
  P measured;
  return contactFlow(now, older, &step, measured, true) && cv::norm(measured - step) < 1.35;
}

// On release the tip can pause, then move transversely as it lifts.
// A narrow arrow/letter may have too few corners for a similarity fit.
// Require a unique along-edge peak and a matching transverse edge at the
// same location. A bare line, plateau or blank sheet cannot pass.
bool contactSettle(const cv::Mat &now, const cv::Mat &before, P &step) {
  CV_Assert(now.size() == cv::Size(80, 144) && before.size() == now.size() &&
            now.type() == CV_8U && before.type() == CV_8U);
  struct Edge { int x, y, v; };
  std::array<Edge, 256> points;
  int n = 0;
  for (int y = 1; y < 143; ++y) {
    const auto *top = now.ptr<uint8_t>(y - 1), *bottom = now.ptr<uint8_t>(y + 1);
    for (int x = 1; x < 79; ++x) {
      const int g = bottom[x] - top[x];
      if (std::abs(g) >= 28) {
        if (n == int(points.size()))
          return false;
        points[n++] = {x, y, g};
      }
    }
  }
  if (n < 20)
    return false;
  constexpr int dx = 7, dy = 20;
  double scores[2 * dy + 1][2 * dx + 1]{};
  int u = 0, v = 0;
  double peak = 0;
  for (int y = -dy; y <= dy; ++y)
    for (int x = -dx; x <= dx; ++x) {
      int aa = 0, bb = 0, ab = 0, used = 0;
      for (int k = 0; k < n; ++k) {
        const auto &e = points[k];
        const int i = e.x + x, j = e.y + y;
        if (i < 1 || i >= 79 || j < 1 || j >= 143)
          continue;
        int g = before.ptr<uint8_t>(j + 1)[i] - before.ptr<uint8_t>(j - 1)[i];
        aa += e.v * e.v;
        bb += g * g;
        ab += e.v * g;
        ++used;
      }
      if (used * 4 < 3 * n || bb < 20000)
        continue;
      double score = 2. * ab / (aa + bb);
      scores[y + dy][x + dx] = score;
      if (score > peak) {
        peak = score;
        u = x;
        v = y;
      }
    }
  if (peak < .85 || std::abs(u) == dx || std::abs(v) == dy)
    return false;
  for (int y = -dy; y <= dy; ++y)
    for (int x = -dx; x <= dx; ++x)
      if ((std::abs(x - u) > 2 || std::abs(y - v) > 2) && scores[y + dy][x + dx] > peak - .07)
        return false;
  auto offset = [&](int x, int y) {
    const double a = scores[v + dy - y][u + dx - x], b = scores[v + dy + y][u + dx + x];
    return 2 * peak - a - b > .001 ? .5 * (b - a) / (2 * peak - a - b) : 0.;
  };
  step = {u + offset(1, 0), v + offset(0, 1)};
  int aa = 0, bb = 0, ab = 0;
  for (int y = std::max(1, 1 - v); y < std::min(143, 143 - v); y += 2) {
    auto *a = now.ptr<uint8_t>(y), *b = before.ptr<uint8_t>(y + v);
    for (int x = std::max(1, 1 - u); x < std::min(79, 79 - u); ++x) {
      int m = a[x + 1] - a[x - 1], l = b[x + u + 1] - b[x + u - 1];
      aa += m * m;
      bb += l * l;
      ab += l * m;
    }
  }
  return aa > 100000 && bb > 100000 && 2. * ab > .82 * (aa + bb);
}

// At the entrance to a table, only the rim of the last frame may see
// the border. Require a single thin ridge spanning three height bands.
bool contactBorder(const cv::Mat &image, std::array<double, 3> &centres) {
  for (int band = 0; band < 3; ++band) {
    std::array<int, 80> votes{};
    std::array<double, 80> positions{};
    for (int y = 5 + 45 * band; y < 50 + 45 * band; y += 2) {
      const auto *p = image.ptr<uint8_t>(y);
      for (int x = 2; x < 78; ++x) {
        if (p[x] >= p[x - 1] || p[x] > p[x + 1] || std::min(p[x - 2], p[x + 2]) - p[x] < 24)
          continue;
        const double centre = x + .5 * (p[x - 1] - p[x + 1]) / (p[x - 1] + p[x + 1] - 2 * p[x]);
        for (int k = x - 1; k <= x + 1; ++k) {
          ++votes[k];
          positions[k] += centre;
        }
      }
    }
    const int at = std::max_element(votes.begin(), votes.end()) - votes.begin();
    // At least 16 of 23 rows. Two competing ridges cannot identify a cell.
    if (votes[at] < 16)
      return false;
    centres[band] = positions[at] / votes[at];
    for (int i = 1; i < 79; ++i)
      if (votes[i] >= 16 && std::abs(i - centres[band]) > 3)
        return false;
  }
  return std::abs(centres[0] + centres[2] - 2 * centres[1]) < 1. &&
         std::abs(centres[0] - centres[2]) < 6;
}

} // namespace

bool ImageMotion::measureTable(const cv::Mat &now, const cv::Mat &before, PaperLink &link) {
  if (now.size() != cv::Size(80, 144) || before.size() != now.size() ||
      now.type() != CV_8U || before.type() != CV_8U)
    return false;
  std::array<double, 3> a, b;
  if (!contactBorder(now, a) || !contactBorder(before, b))
    return false;
  double dx = 0;
  for (int i = 0; i < 3; ++i)
    dx += (b[i] - a[i]) / 3;
  if (dx < .6 || dx > 36)
    return false;
  for (int i = 0; i < 3; ++i)
    if (std::abs(b[i] - a[i] - dx) > .95)
      return false;

  // A border measures horizontal travel only. Locate the vertical step
  // independently on shared letters and rules, excluding the border.
  // Perspective can make their horizontal displacement differ slightly.
  // Sample one neighbour beyond the admissible range. A valid
  // fractional displacement (e.g. 9.7) can peak at the last integer.
  constexpr int limit = 10, range = limit + 1;
  std::array<double, 2 * range + 1> scores{};
  const int lag = int(std::lround(dx));
  for (int offset = std::max(1, lag - 4); offset <= lag + 4; ++offset) {
    std::array<int, 40> columns{};
    int count = 0;
    for (int x = 0; x < now.cols - offset; x += 2)
      if (std::abs(x - a[1]) >= 3 && std::abs(x + offset - b[1]) >= 3)
        columns[count++] = x;
    for (int shift = -range; shift <= range; ++shift) {
      // At most 118 * 40 byte differences per score.
      int ab = 0, aa = 0, bb = 0;
      for (int y = range + 2; y < now.rows - range - 2; ++y) {
        const auto *u = now.ptr<uint8_t>(y - 2), *v = now.ptr<uint8_t>(y + 2);
        const auto *p = before.ptr<uint8_t>(y + shift - 2) + offset;
        const auto *q = before.ptr<uint8_t>(y + shift + 2) + offset;
        for (int k = 0; k < count; ++k) {
          const int x = columns[k], m = v[x] - u[x], n = q[x] - p[x];
          if (std::max(std::abs(m), std::abs(n)) < 14)
            continue;
          aa += m * m;
          bb += n * n;
          ab += m * n;
        }
      }
      if (aa > 15000 && bb > 15000)
        scores[shift + range] = std::max(scores[shift + range], ab / std::sqrt(double(aa) * bb));
    }
  }
  const int peak = std::max_element(scores.begin(), scores.end()) - scores.begin();
  if (!peak || peak == 2 * range || scores[peak] < .75)
    return false;
  for (int k = 0; k <= 2 * range; ++k)
    if (std::abs(k - peak) > 2 && scores[k] > scores[peak] - .10)
      return false;
  const double left = scores[peak - 1], right = scores[peak + 1];
  const double curve = 2 * scores[peak] - left - right;
  if (curve < .01)
    return false;
  const double dy = peak - range + .5 * (right - left) / curve;
  if (std::abs(dy) >= limit)
    return false;
  link.translation = true;
  link.count = 0;
  link.local = H(1, 0, dx, 0, 1, dy, 0, 0, 1);
  return true;
}

bool ImageMotion::recoverField(const cv::Mat &now, const cv::Mat &last, const cv::Mat &older,
                               const H &prior, P travel, PaperLink &adjacent, PaperLink &skip) {
  if (!(travel.x > 1 && travel.x < 44 && std::abs(travel.y) < 18))
    return false;
  const P centre(80, 60);
  std::vector<cv::Point2f> weak;
  cv::goodFeaturesToTrack(now, weak, 96, .004, 3);
  const H search(1, 0, travel.x, 0, 1, travel.y, 0, 0, 1);
  PaperLink local, span;
  if (!estimate(now, last, weak, local, &search) || local.count < 9)
    return false;
  const auto step = project(local.local, centre) - centre;
  const auto chain = prior * local.local;
  if (step.x <= 0 || cv::norm(step - travel) > 2.6 ||
      !estimate(now, older, weak, span, &chain, nullptr, true) || span.count < 8 ||
      chainVotes(chain, span) * 10 < 9 * span.count)
    return false;
  adjacent = local;
  skip = span;
  return true;
}

bool ImageMotion::grain(Frame &frame, const cv::Mat &gray) const {
  if (!previousGood_ || lastCoarse_.empty())
    return false;
  frame.budget->require(512 * 1024);
  PaperLink measured;
  if (!paperTexture(gray, lastCoarse_, measured))
    return false;
  frame.grainStep = P(measured.local(0, 2), measured.local(1, 2));
  return true;
}
// At the lip of an icon the normal corner list may contain only the
// border. Require a unique two-dimensional overlap at two heights, then
// remeasure weaker points in both directions before opening a new piece.
static bool contactOverlap(const cv::Mat &now, const cv::Mat &before, PaperLink &result) {
  if (now.size() != cv::Size(80, 144) || before.size() != now.size())
    return false;
  cv::Point votes[4];
  int count = 0;
  const cv::Rect search(0, 0, 80, 144);
  for (int y : {12, 42, 72, 102}) {
    const cv::Rect tile(5, y, 43, 29);
    const auto region = cv::Rect(1, y - 10, 78, 49) & search;
    cv::Mat scores;
    contactScores(before(region), now(tile), scores, 3);
    double best, other;
    cv::Point peak;
    cv::minMaxLoc(scores, nullptr, &best, nullptr, &peak);
    if (best < .91 || !peak.y || peak.y + 1 == scores.rows ||
        peak.x <= 4 || peak.x + 1 == scores.cols)
      continue;
    scores(cv::Rect(peak.x - 2, peak.y - 2, 5, 5) &
           cv::Rect(0, 0, scores.cols, scores.rows)).setTo(-2);
    cv::minMaxLoc(scores, nullptr, &other);
    if (other > best - .08)
      continue;
    const auto vote = peak + region.tl() - tile.tl();
    for (int i = 0; i < count; ++i)
      if (cv::norm(vote - votes[i]) > 2.5)
        return false;
    votes[count++] = vote;
  }
  if (count < 2)
    return false;
  P d;
  for (int i = 0; i < count; ++i) d += P(votes[i]);
  d *= 1. / count;
  const H seed(1,0,d.x, 0,1,d.y, 0,0,1);
  std::vector<cv::Point2f> points;
  cv::goodFeaturesToTrack(now, points, 80, .005, 3);
  PaperLink measured;
  if (!estimate(now, before, points, measured, &seed) || measured.count < 8 ||
      cv::norm(project(measured.local, {40,72}) - P(40,72) - d) > 1.5 ||
      !supportsUprightStep(now.data, before.data, measured.local))
    return false;
  result = measured;
  return true;
}

static cv::Mat paperDetail(const cv::Mat &m) {
  cv::Mat x, blur;
  m.convertTo(x, CV_32F);
  cv::GaussianBlur(x, blur, {11,11}, 2.5);
  x -= blur;
  cv::min(x, 5., x);
  cv::max(x, -5., x);
  return x;
}

// Test the proposed two-step map against paper not used as an adjacent
// pair. Rectify the perspective first; a raw translation is biased when
// a tile changes scale over two camera steps.
static bool fibreSpan(const cv::Mat &current, const cv::Mat &older, const H &chain) {
  if (older.size() != current.size() || current.size() != cv::Size(160,120))
    return false;
  cv::Mat warped;
  cv::warpPerspective(older, warped, chain, current.size(), cv::INTER_LINEAR | cv::WARP_INVERSE_MAP);
  const auto a = paperDetail(current), b = paperDetail(warped);
  int agree = 0, tested = 0;
  int minY = 120, maxY = 0, minX = 160, maxX = 0;
  for (int y : {14,36,58,80}) {
    for (int x : {20,42,64,86,108}) {
      bool inside = true;
      for (int v : {y-9,y+28})
        for (int u : {x-9,x+28}) {
          const auto p = project(chain,{double(u),double(v)});
          inside &= p.x >= 14 && p.x < 159 && p.y >= 0 && p.y < 119;
        }
      if (!inside) continue;
      const cv::Rect tile(x,y,20,20);
      cv::Mat scores;
      cv::matchTemplate(b(cv::Rect(x-4,y-4,28,28)), a(tile), scores, cv::TM_CCOEFF_NORMED);
      double peak, next;
      cv::Point at;
      cv::minMaxLoc(scores,nullptr,&peak,nullptr,&at);
      if (peak < .32) continue;
      scores(cv::Rect(at.x-2,at.y-2,5,5) & cv::Rect(0,0,9,9)).setTo(-2);
      cv::minMaxLoc(scores,nullptr,&next);
      if (peak < next+.09) continue;
      ++tested;
      if (cv::norm(at-cv::Point(4,4)) > 1.5) continue;
      ++agree;
      minY = std::min(minY,y); maxY = std::max(maxY,y);
      minX = std::min(minX,x); maxX = std::max(maxX,x);
    }
  }
  return agree >= 4 && agree*4 >= tested*3 && maxY-minY >= 22 && maxX-minX >= 22;
}

// On pale paper, printed rules identify the direction normal to the
// rule but not motion along it. Track the less prominent paper texture
// at the detail scale. A bright/dark edge may not dominate the vote.
bool ImageMotion::measureFibres(const cv::Mat &current, const cv::Mat &previous, PaperLink &link) {
  const bool compact = current.size() == cv::Size(80,144);
  if ((!compact && current.size() != cv::Size(160,120)) || current.size() != previous.size())
    return false;
  const cv::Mat a = paperDetail(current), b = paperDetail(previous);
  const cv::Rect bounds(0, 0, current.cols, current.rows);
  const P centre(current.cols*.5, current.rows*.5);
  std::array<P,16> from, travel;
  unsigned votes = 0;
  for (int row = 0; row < 4; ++row) {
    const int y = 12 + row * (compact ? 30 : 22);
    for (int col = 0; col < 4; ++col) {
      const int x = compact ? 6 + 12*col : 20 + 25*col;
      const cv::Rect patch(x,y,22,22);
      const auto field = cv::Rect(x, y - 11, compact ? 56 : 74, 46) & bounds;
      cv::Mat scores;
      cv::matchTemplate(b(field), a(patch), scores, cv::TM_CCOEFF_NORMED);
      cv::Point peak;
      double best, other;
      cv::minMaxLoc(scores, nullptr, &best, nullptr, &peak);
      if (best < (compact ? .41 : .275) || peak.x < 4 || peak.y == 0 ||
          peak.x + 1 == scores.cols || peak.y + 1 == scores.rows)
        continue;
      const auto refine = [&](int i, int j) {
        const double l = scores.at<float>(peak.y-j,peak.x-i), r = scores.at<float>(peak.y+j,peak.x+i);
        return 2*best-l-r > .015 ? .5*(r-l)/(2*best-l-r) : 0.;
      };
      const P delta(refine(1,0),refine(0,1));
      scores(cv::Rect(peak.x-3,peak.y-3,7,7) & cv::Rect(0,0,scores.cols,scores.rows)).setTo(-2);
      cv::minMaxLoc(scores,nullptr,&other);
      if (best - other < .085)
        continue;
      const auto shift = field.tl() + peak - patch.tl();
      // A paper fibre must return to the same tile in reverse.
      const auto test = cv::Rect(x-6,y-6,34,34);
      cv::matchTemplate(a(test), b(patch+shift), scores, cv::TM_CCOEFF_NORMED);
      cv::Point back;
      cv::minMaxLoc(scores,nullptr,nullptr,nullptr,&back);
      if (cv::norm(back - cv::Point(6,6)) > 1.)
        continue;
      from[votes] = P(x+10.5,y+10.5);
      travel[votes++] = P(shift) + delta;
    }
  }
  if (votes < 6)
    return false;
  // A tilted page introduces a gradual change of displacement across
  // the field. Fit that change from distributed, independent tiles.
  H fit = H::eye();
  PaperLink result;
  for (int round = 0; round < 3; ++round) {
    H lhs = H::zeros();
    cv::Vec3d sx{}, sy{};
    result.count = 0;
    P lo(160,120), hi;
    for (unsigned i = 0; i < votes; ++i) {
      const P p = from[i], d = travel[i];
      if (round && cv::norm(project(fit,p)-p-d) > (round == 1 ? 2. : 1.25))
        continue;
      const cv::Vec3d u(p.x-centre.x,p.y-centre.y,1);
      lhs += u * u.t();
      sx += u*d.x;
      sy += u*d.y;
      lo.x = std::min(lo.x,p.x); lo.y = std::min(lo.y,p.y);
      hi.x = std::max(hi.x,p.x); hi.y = std::max(hi.y,p.y);
      result.matches[result.count++] = {cv::Point2f(p),cv::Point2f(p+d)};
    }
    if (result.count < 6 || result.count * 4 < votes * 3 ||
        hi.x-lo.x < (compact ? 23 : 40) || hi.y-lo.y < 40 || cv::determinant(lhs) < 1e5)
      return false;
    const auto inverse = lhs.inv();
    const auto dx = inverse*sx, dy = inverse*sy;
    if (dx[2] <= 4 || dx[2] > 50 || std::abs(dy[2]) > 10 ||
        std::hypot(dx[0],dy[1]) > .165 ||
        std::hypot(dx[1],dy[0]) > .09)
      return false;
    fit = H(1+dx[0],dx[1],dx[2]-centre.x*dx[0]-centre.y*dx[1],
            dy[0],1+dy[1],dy[2]-centre.x*dy[0]-centre.y*dy[1],0,0,1);
  }
  if (chainVotes(fit,result) != result.count)
    return false;
  result.local = fit;
  link = result;
  return true;
}

// A tilted contact sensor can magnify the advancing side by 15-25%
// per step. Match small high-pass patches before trying translations.
// Paper is locally planar: to first order the longitudinal scale change
// is twice the transverse change. Use that constraint only to find a
// consensus, then fit both displacements from the observed patches.
static cv::Mat contactInk(const cv::Mat &gray) {
  cv::Mat blur, ink;
  cv::GaussianBlur(gray, blur, {7, 9}, 1.4, 2.);
  cv::addWeighted(gray, 8, blur, -8, 128, ink);
  return ink;
}

// Refine a unique interior peak before masking its neighbourhood.
// Both ink and fibre searches use the same subpixel convention.
static bool contactPeak(cv::Mat &scores, double minimum, double separation,
                        int radius, cv::Point &at, P &delta, bool repeatedRows = false) {
  double best, other;
  cv::minMaxLoc(scores, nullptr, &best, nullptr, &at);
  if (best < minimum || !at.x || !at.y || at.x + 1 == scores.cols || at.y + 1 == scores.rows)
    return false;
  auto refine = [&](int i, int j) {
    const double l = scores.at<float>(at.y - j, at.x - i);
    const double r = scores.at<float>(at.y + j, at.x + i);
    return 2 * best - l - r > (radius == 3 ? .015 : .01) ? .5 * (r - l) / (2 * best - l - r) : 0.;
  };
  delta = P(refine(1, 0), refine(0, 1));
  scores(cv::Rect(at.x - 2, at.y - radius, 5, 2 * radius + 1) &
         cv::Rect(0, 0, scores.cols, scores.rows)).setTo(-2);
  cv::minMaxLoc(scores, nullptr, &other);
  // Repeated rows can have very similar ink. Only accept a near-exact
  // fibre match if the competing residual is at least four times larger.
  return best - other >= separation ||
         (repeatedRows && best > .985 && other < .995 && 4 * (1 - best) < 1 - other);
}

static bool tiltedContact(const cv::Mat &a, const cv::Mat &b, PaperLink &link) {
  std::array<P,24> point, shift;
  unsigned count = 0;
  const cv::Rect bounds(0,0,a.cols,a.rows);
  cv::Mat scores;
  for (int y : {36,52,68,84,100,116}) {
    for (int x : {4,16,30,43}) {
      const cv::Rect tile(x,y,12,16);
      const cv::Rect field = cv::Rect(x,y-11,45,38) & bounds;
      contactScores(b(field),a(tile),scores,2);
      cv::Point at;
      P delta;
      if (!contactPeak(scores, .46, .07, 3, at, delta) || at.x < 4)
        continue;
      const auto d = at + field.tl() - tile.tl();
      const auto back = cv::Rect(x-4,y-4,20,24);
      contactScores(a(back),b(tile+d),scores,2);
      cv::Point reverse;
      cv::minMaxLoc(scores,nullptr,nullptr,nullptr,&reverse);
      if (cv::norm(reverse-cv::Point(4,4)) > 1.5)
        continue;
      point[count] = P(x+5.5,y+7.5);
      shift[count++] = P(d) + delta;
    }
  }
  if (count < 6)
    return false;
  unsigned support = 0;
  H model = H::eye();
  for (unsigned i=0; i<count; ++i) {
    for (unsigned j=i+1; j<count; ++j) {
      const P span = point[j]-point[i];
      if (std::abs(span.x) < 22)
        continue;
      const double slope = (shift[j].x-shift[i].x)/span.x;
      if (std::abs(slope) < .045 || std::abs(slope) > .29)
        continue;
      const H candidate(1+slope,0,shift[i].x-slope*point[i].x,
                        0,1+slope*.5,shift[i].y-slope*.5*point[i].y,0,0,1);
      unsigned n = 0;
      for (unsigned k=0; k<count; ++k)
        n += cv::norm(project(candidate,point[k])-point[k]-shift[k]) < 1.8;
      if (n > support) {
        model = candidate;
        support = n;
      }
    }
  }
  if (support < 6 || support*3 < count*2)
    return false;
  const P centre(40,72);
  PaperLink result;
  for (int round=0; round<2; ++round) {
    H normal = H::zeros();
    cv::Vec3d sx{}, sy{};
    result.count = 0;
    P lo(80,144), hi;
    for (unsigned i=0; i<count; ++i) {
      const P p = point[i], d = shift[i];
      if (cv::norm(project(model,p)-p-d) > (round ? 1.3 : 1.8))
        continue;
      const cv::Vec3d u(p.x-centre.x,p.y-centre.y,1);
      normal += u*u.t();
      sx += u*d.x;
      sy += u*d.y;
      lo.x = std::min(lo.x,p.x); lo.y = std::min(lo.y,p.y);
      hi.x = std::max(hi.x,p.x); hi.y = std::max(hi.y,p.y);
      result.matches[result.count++] = {cv::Point2f(p),cv::Point2f(p+d)};
    }
    if (result.count < 6 || result.count*3 < count*2 || hi.x-lo.x < 22 || hi.y-lo.y < 16 ||
        cv::determinant(normal) < 1e5)
      return false;
    const auto inverse = normal.inv();
    const auto dx = inverse*sx, dy = inverse*sy;
    if (dx[2] <= 4 || dx[2] > 31 || std::abs(dy[2]) > 10 ||
        std::abs(dx[0]) > .29 || std::abs(dy[1]-.5*dx[0]) > .08 ||
        std::hypot(dx[1],dy[0]) > .085)
      return false;
    model = H(1+dx[0],dx[1],dx[2]-centre.x*dx[0]-centre.y*dx[1],
              dy[0],1+dy[1],dy[2]-centre.x*dy[0]-centre.y*dy[1],0,0,1);
  }
  if (chainVotes(model,result) != result.count)
    return false;
  result.local = model;
  link = result;
  return true;
}

// When only faint paper fibres remain, rectify the optical slope measured
// on printed strokes. Search the rectified images in both directions.
// Each constraint below is an actual peak, never an extrapolated velocity.
static bool sheetMotion(const cv::Mat &now, const cv::Mat &before, double slope, PaperLink &link,
                        bool wide = false, P prediction = {}, cv::Mat *detailNow = nullptr,
                        const cv::Mat &detailBefore = {}) {
  if ((!wide && std::abs(slope) < .0015) || std::abs(slope) > .0055)
    return false;
  const H origin(1,0,39.5,0,1,(now.rows-1)*.5,0,0,1);
  const H map = origin * H(1,0,0,0,1,0,-slope,0,1) * origin.inv();
  auto detail = [&](const cv::Mat &source) {
    cv::Mat view, high, low;
    if (slope == 0.)
      view = source;
    else
      cv::warpPerspective(source, view, map, source.size(), cv::INTER_LINEAR | cv::WARP_INVERSE_MAP);
    view.convertTo(high,CV_32F);
    cv::GaussianBlur(high,low,{7,9},1.,1.4);
    high -= low;
    cv::min(high,5,high);
    cv::max(high,-5,high);
    return high;
  };
  const auto a = detail(now), b = detailBefore.empty() ? detail(before) : detailBefore;
  if (detailNow) *detailNow = a;
  cv::Mat scores;
  std::array<P,18> point, shift;
  unsigned count = 0;
  const int rows = wide ? (now.rows < 100 ? 3 : 6) : 4;
  for (int r = 0; r < rows; ++r) {
    const int y = wide ? 10 + (now.rows - 46) * r / (rows - 1) : 20 + r * 26;
    for (int col = 0; col < 3; ++col) {
      const int x = 4 + (wide ? 6 : 13) * col;
      // Bound the search around the last measured displacement. Keep
      // the whole range on acquisition and never substitute a prediction
      // for a missing peak.
      const bool guided = wide && prediction.x >= 26;
      const int left = guided ? std::max(20, std::min(29, cvRound(prediction.x) - 7)) : wide ? 20 : 5;
      const int top = guided ? std::max(-8, std::min(-2, cvRound(prediction.y) - 5)) : -8;
      const cv::Rect tile(x, y, 20, 26);
      const cv::Rect region(x + left, y + top, guided ? 34 : wide ? 43 : 42, guided ? 36 : 42);
      textureScores(b(region),a(tile),scores);
      cv::Point at;
      P refine;
      if (!contactPeak(scores, wide ? .18 : .215, wide ? .05 : .065, 2, at, refine, wide))
        continue;
      const auto travel = at + region.tl() - tile.tl();
      // Exclude artificial edges from the rectified image border.
      bool inside = true;
      for (const auto &box : {tile, tile + travel})
        for (int v : {box.y - 4, box.y + box.height + 3})
          for (int u : {box.x - 3, box.x + box.width + 2}) {
            const auto p = project(map, P(u, v));
            inside &= p.x >= 0 && p.x < 79 && p.y >= 0 && p.y < now.rows - 1;
          }
      if (!inside)
        continue;
      textureScores(a(cv::Rect(x-4,y-4,28,34)),b(tile+travel),scores);
      cv::Point reverse;
      cv::minMaxLoc(scores,nullptr,nullptr,nullptr,&reverse);
      if (cv::norm(reverse-cv::Point(4,4)) > 1.)
        continue;
      point[count] = P(x+9.5,y+12.5);
      shift[count++] = P(travel) + refine;
    }
  }
  if (count < 6)
    return false;
  P average;
  if (wide) {
    unsigned best = 0;
    for (unsigned i = 0; i < count; ++i) {
      unsigned n = 0;
      P sum;
      for (unsigned j = 0; j < count; ++j)
        if (cv::norm(shift[i] - shift[j]) < 1.45) {
          sum += shift[j];
          ++n;
        }
      if (n > best) {
        best = n;
        average = sum * (1. / n);
      }
    }
    if (best < 6 || best * 4 < count * 3 || average.x < 26)
      return false;
  } else {
    for (unsigned i=0; i<count; ++i)
      average += shift[i];
    average *= 1./count;
  }
  P lo(now.cols, now.rows), hi;
  PaperLink measured;
  for (unsigned i=0; i<count; ++i) {
    if (cv::norm(shift[i]-average) > 1.1) {
      if (wide) continue;
      return false;
    }
    lo.x = std::min(lo.x,point[i].x); lo.y = std::min(lo.y,point[i].y);
    hi.x = std::max(hi.x,point[i].x); hi.y = std::max(hi.y,point[i].y);
    measured.matches[measured.count++] = {cv::Point2f(project(map,point[i])), cv::Point2f(project(map,point[i]+shift[i]))};
  }
  // Linearize only the seed; the metric fit consumes the measured points.
  const H step = map * H(1,0,average.x,0,1,average.y,0,0,1) * map.inv();
  const P c(wide ? 20 : 32,now.rows*.5), o = project(step,c);
  const P u = project(step,c+P(1,0))-o, v = project(step,c+P(0,1))-o;
  const P t = o-u*c.x-v*c.y;
  measured.local = H(u.x,v.x,t.x,u.y,v.y,t.y,0,0,1);
  if (wide && (measured.count < 6 || hi.x - lo.x < 10 || hi.y - lo.y < now.rows / 5 ||
               measured.count * 4 < count * 3))
    return false;
  if (chainVotes(measured.local,measured) != measured.count)
    return false;
  link = measured;
  return true;
}

// Check a measured high-scale chain on the two non-adjacent exposures.
// The overlap can be narrower than a character, so require several distinct
// high-pass features across multiple rows, not one repeated straight edge.
static bool tiltedSpan(const cv::Mat &now, const cv::Mat &old, const H &chain) {
  cv::Mat warped;
  cv::warpAffine(old,warped,cv::Matx23d(chain(0,0),chain(0,1),chain(0,2),
      chain(1,0),chain(1,1),chain(1,2)),now.size(),cv::INTER_LINEAR|cv::WARP_INVERSE_MAP);
  int good = 0, total = 0, rows = 0;
  cv::Mat scores;
  for (int y = 12; y + 16 < now.rows; y += 12) {
    bool hit = false;
    for (int x = 4; x <= 44; x += 10) {
      const cv::Rect tile(x,y,10,12), field(x-4,y-4,18,20);
      bool inside = true;
      for (int v : {y-4,y+15})
        for (int u : {x-4,x+13}) {
          const P q = project(chain,P(u,v));
          inside &= q.x >= 0 && q.x < 79 && q.y >= 0 && q.y < now.rows-1;
        }
      if (!inside)
        continue;
      contactScores(warped(field),now(tile),scores,2);
      double peak, other;
      cv::Point at;
      cv::minMaxLoc(scores,nullptr,&peak,nullptr,&at);
      if (peak < .58)
        continue;
      scores(cv::Rect(at.x-2,at.y-2,5,5) & cv::Rect(0,0,9,9)).setTo(-2);
      cv::minMaxLoc(scores,nullptr,&other);
      if (peak-other < .10)
        continue;
      ++total;
      if (cv::norm(at-cv::Point(4,4)) <= 1.5) {
        ++good;
        hit = true;
      }
    }
    rows += hit;
  }
  return good >= 3 && rows >= 2 && good*4 >= total*3;
}

// Check the actual strip shared by two non-adjacent views. At high
// speed it can be too narrow for a square tile. Sample along its length
// and compare against offsets on both axes, including competing peaks.
enum class StripEvidence { Insufficient, Consistent, Conflict };

static StripEvidence stripSpan(const cv::Mat &now, const cv::Mat &older, const H &chain) {
  const P mid(40, now.rows*.5);
  if (project(chain, mid).x < 90 || project(chain, {10.,mid.y}).x >= now.cols + 4)
    return StripEvidence::Insufficient;
  cv::Mat warped;
  cv::warpPerspective(older,warped,chain,{28,now.rows},cv::INTER_LINEAR|cv::WARP_INVERSE_MAP);
  const auto a = contactInk(now), b = contactInk(warped);
  int votes = 0, tested = 0;
  for (int y = 8; y + 24 < now.rows; y += 23) {
    int width = 0;
    for (int x = 1; x <= 24; ++x) {
      bool valid = true;
      for (int v : {y-5,y+23}) {
        const P q = project(chain,{double(x),double(v)});
        valid &= q.x > 2 && q.x < 78 && q.y > 1 && q.y < now.rows-2;
      }
      if (!valid) break;
      width = x;
    }
    if (width < 9) continue;
    cv::Mat scores;
    cv::matchTemplate(b(cv::Rect(1,y-3,width,25)),a(cv::Rect(4,y,width-6,19)),scores,cv::TM_CCOEFF_NORMED);
    double peak, other;
    cv::Point at;
    cv::minMaxLoc(scores,nullptr,&peak,nullptr,&at);
    if (peak < .35) continue;
    scores(cv::Rect(at.x-1,at.y-1,3,3) & cv::Rect(0,0,7,7)).setTo(-2);
    cv::minMaxLoc(scores,nullptr,&other);
    if (other + .07 > peak) continue;
    ++tested;
    votes += cv::norm(at-cv::Point(3,3)) <= 1.5;
  }
  if (votes >= 2 && votes * 4 >= tested * 3)
    return StripEvidence::Consistent;
  if (tested >= 2 && votes * 2 < tested)
    return StripEvidence::Conflict;
  return StripEvidence::Insufficient;
}

// Convert both ends of each measured pair with the same pixel-centre
// convention. The full field refines at twice the common search scale.
static void changeGrid(PaperLink &link, const H &to, const H &from) {
  if (!link.count && !link.translation)
    return;
  link.local = to * link.local * from;
  for (unsigned i = 0; i < link.count; ++i) {
    auto &pair = link.matches[i];
    pair.from = project(to, pair.from);
    pair.to = project(to, pair.to);
  }
}

void ImageMotion::observe(Frame &f, bool uprightPaper, const cv::Mat *selectedBlur) {
  if (f.index != next_ || !f.match())
    throw std::runtime_error("paper_sequence");
  // Account for the two thumbnails and bounded working images before
  // extracting corners. No full-resolution view is saved by this tracker.
  const PaperSpace space(f.fullField(), f.rotation, uprightPaper);
  const bool full = space.full, upright = space.upright, native = space.contact();
  f.budget->require((2 + sizeof(float)) * 80 * 144 + 512 * 1024 + (full ? 3 * 160 * 120 : native ? 3 * 80 * 144 : 0));
  cv::Mat now, coarseNow, paper, sweepDetail;
  bool verifiedOverlap = false;
  if (full) {
    cv::resize(f.raw(), paper, {160,120}, 0, 0, cv::INTER_AREA);
    if (f.darkPaper.enabled()) {
      now.create(paper.size(), CV_8U);
      f.darkPaper.apply(paper.data, now.data, paper.total());
      cv::GaussianBlur(now, now, {3, 3}, 0);
    } else
      cv::GaussianBlur(paper, now, {3, 3}, 0);
    coarseNow = f.thumbnail().clone();
  } else {
    if (upright)
      coarseNow = f.thumbnail().clone();
    if (native && selectedBlur)
      now = *selectedBlur;
    else if (native)
      contactBlur(f.thumbnail(), now);
    else
      cv::GaussianBlur(f.thumbnail(), now, {3, 3}, 0);
  }
  // Contact detail is used only after a normal registration misses.
  // Cache it lazily on the same two coarse owners as the fast path.
  auto ink = [](cv::Mat &cache, const cv::Mat &coarse) -> const cv::Mat & {
    if (cache.empty())
      cache = contactInk(coarse);
    return cache;
  };
  if (next_) {
    auto links = std::make_shared<PaperLinks>(f.budget);
    std::vector<cv::Point2f> corners;
    const bool grain = upright && f.grainStep.x > 0;
    cv::Point seed;
    bool ok = false, validatedStep = false, fibre = false;
    const double dt = double(f.timestamp) - previousTime_;
    const H lastStep = full ? down * prior_ * up : prior_;
    const P centre(40, space.rows() * .5);
    const P priorTravel = previousGood_ ? project(lastStep, centre) - centre : P();
    const bool fast = priorTravel.x > 26;
    bool rapid = false;
    auto sweep = [&]() {
      if (grain || dt <= 0 || dt >= 50000 || (!upright && !full))
        return;
      PaperLink measured;
      // A weak projective seed describes the tilt across a fast sweep.
      // Only multi-row, reciprocal measurements can accept it.
      const double slope = native ? .002 : 0.;
      if (!sheetMotion(coarseNow, lastCoarse_, slope, measured, true, priorTravel,
                       &sweepDetail, lastSweep_))
        return;
      // A repeated column one pitch away also has a sharp peak. A
      // sudden acceleration must agree with the independent older view.
      const double expected = velocity_.x * dt / (full ? 2. : 1.);
      const double travel = project(measured.local, centre).x - centre.x;
      if (previousGood_ && next_ > 1 && expected > 0 &&
          std::abs(travel - expected) > std::max(8., expected * .55) &&
          stripSpan(coarseNow, olderCoarse_, lastStep * measured.local) != StripEvidence::Consistent)
        return;
      if (full)
        changeGrid(measured, up, down);
      links->adjacent = measured;
      links->wideRecovered = validatedStep = rapid = ok = true;
    };
    if (fast) sweep();
    if (!rapid && !grain) {
      if (native)
        contactCorners(now, corners);
      else
        cv::goodFeaturesToTrack(now, corners, 48, .025, 5);
    }
    if (grain) {
      links->adjacent.translation = true;
      links->adjacent.local = H(1, 0, f.grainStep.x, 0, 1, f.grainStep.y, 0, 0, 1);
      links->texture = ok = true;
    } else if (!rapid && full) {
      if (f.hasCoarseShift) {
        seed = f.coarseShift;
        ok = true;
      } else
        ok = paperShift(coarseNow, lastCoarse_, seed);
      if (ok) {
        seed *= 2;
        ok = estimate(now, last_, corners, links->adjacent, nullptr, &seed);
      }
      // A stationary bezel and isolated letters can split the tile vote.
      // Try a broad gradient peak, still requiring bidirectional matches.
      if (!ok && coarse(coarseNow, lastCoarse_, seed)) {
        seed *= 2;
        links->adjacent.count = 0;
        ok = estimate(now, last_, corners, links->adjacent, nullptr, &seed);
      }
    } else if (!rapid && native) {
      // Predict only the search centre. A new two-way measurement is
      // required for every pair, with full reacquisition on disagreement.
      PaperLink measured;
      ok = previousGood_ && !previousTexture_ &&
           estimate<2>(now, last_, corners, measured, &prior_) && measured.count >= 10 &&
           supportsUprightStep(coarseNow.data, lastCoarse_.data, measured.local, true);
      if (ok) {
        links->adjacent = measured;
        validatedStep = true;
      } else
        ok = estimate<2>(now, last_, corners, links->adjacent);
      // A repeated letter can yield a weak, backwards corner match.
      // Replace it only with a fresh forward fit and a non-adjacent check.
      const bool reversal = ok && previousGood_ && next_ >= 2 && previousFibre_ &&
                            links->adjacent.count < 10 && project(links->adjacent.local,{40,72}).x < 40;
      if ((!ok || reversal) && f.timestamp > previousTime_ &&
          double(f.timestamp)-previousTime_ < 50000 &&
          (!previousGood_ || previousFibre_ || project(prior_, {40,72}).x > 48) &&
          (tiltedContact(ink(paper,coarseNow),ink(lastPaper_,lastCoarse_),measured) ||
           (previousGood_ && sheetMotion(coarseNow,lastCoarse_,contactSlope_,measured))) &&
          (!reversal || tiltedSpan(ink(paper,coarseNow),ink(olderPaper_,olderCoarse_),prior_*measured.local))) {
        links->adjacent = measured;
        links->textureSpan = reversal;
        links->wideRecovered = validatedStep = fibre = ok = true;
      }
    } else if (!rapid)
      ok = estimate(now, last_, corners, links->adjacent);
    if (!fast && !ok && (!previousGood_ || priorTravel.x > 14))
      sweep();
    // Track the earlier ink into the current frame: new ink can enter
    // at the top during lift. Require agreement with the preceding two
    // views. Never accept a horizontal backstroke as a lift.
    if (!ok && upright && previousGood_ && next_ > 2 && f.timestamp > previousTime_ &&
        double(f.timestamp) - previousTime_ < 40000 &&
        std::abs(project(prior_, {40, 72}).x - 40) < 6.) {
      P d, span;
      if (contactSettle(last_, now, d) && (d.x < 1. || std::abs(d.y) > 2 * d.x) &&
          contactSettle(older_, now, span) &&
          cv::norm(span + (project(prior_, P(40, 72) - d) - P(40, 72))) < 1.35) {
        links->adjacent.translation = true;
        links->adjacent.count = 0;
        links->adjacent.local = H(1, 0, -d.x, 0, 1, -d.y, 0, 0, 1);
        links->textureSpan = ok = true;
      }
    }
    if (!ok && previousGood_) {
      // Use the last velocity only to centre a new search, never as a pose.
      links->adjacent.count = 0;
      ok = estimate(now, last_, corners, links->adjacent, &prior_);
    }
    if (!ok && previousGood_) {
      // A dropped or blurred intervening sample may double the apparent
      // step. Demand the same measured patch consensus as for normal steps.
      auto twice = prior_ * prior_;
      links->adjacent.count = 0;
      ok = estimate(now, last_, corners, links->adjacent, &twice);
    }
    if (!ok && full && previousGood_ && dt > 0) {
      const P predicted = velocity_ * dt;
      if (std::abs(predicted.x) < 40 && std::abs(predicted.y) < 20) {
        const H step(1, 0, predicted.x, 0, 1, predicted.y, 0, 0, 1);
        links->adjacent.count = 0;
        ok = estimate(now, last_, corners, links->adjacent, &step);
      }
    }
    if (!rapid && full && previousGood_ && dt > 0 && ruleTravel_ < now.cols) {
      const P expected = velocity_ * dt;
      const bool weak = !ok || links->adjacent.count < 18 ||
                        std::abs(project(links->adjacent.local, {80, 60}).y - 60 - expected.y) > .65;
      if (weak && ruleProfile(now, last_, expected, links->adjacent)) {
        links->wideRecovered = !ok;
        links->ruleTravel = links->adjacent.local(0, 2) * .5;
        ok = true;
      }
    }
    if (!ok && full) {
      H wide;
      if (wideSeed(now, last_, wide)) {
        links->adjacent.count = 0;
        ok = estimate(now, last_, corners, links->adjacent, &wide);
        // On a fast pass a pair of parallel rules can consume most strong
        // corners. Seek weaker features only when the tile vote agreed.
        // Only for steps beyond the texture matcher's 16-pixel coarse range.
        if (!ok && project(wide, {80, 60}).x - 80 > 32) {
          std::vector<cv::Point2f> detail;
          cv::goodFeaturesToTrack(now, detail, 96, .005, 3);
          const P centre(80, 60);
          const P shift = project(wide, centre) - centre;
          const H translation(1, 0, shift.x, 0, 1, shift.y, 0, 0, 1);
          for (const auto &prediction : {wide, translation}) {
            PaperLink measured;
            if (estimate(now, last_, detail, measured, &prediction) && measured.count >= 8 &&
                cv::norm(project(measured.local, centre) - project(wide, centre)) < 3) {
              links->adjacent = measured;
              ok = true;
              break;
            }
          }
        }
        links->wideRecovered = ok;
      }
    }
    if (!ok && full && previousGood_ && dt > 0)
      ok = trackRules(now, last_, velocity_ * dt, links->adjacent);
    if (!ok && full && previousGood_ && dt > 0) {
      ok = rectifyStep(now, last_, prior_, velocity_ * dt, links->adjacent);
      // If motion changed abruptly, the smoothed velocity can put the
      // optimum on the search boundary. Try the last independently
      // measured step once. Both bands must still verify the residual.
      if (!ok) {
        const P centre(80, 60);
        const P last = project(prior_, centre) - centre;
        if (cv::norm(last - velocity_ * dt) > 2)
          ok = rectifyStep(now, last_, prior_, last, links->adjacent);
      }
      links->wideRecovered = ok;
    }
    // A tip shadow can remain almost stationary while the paper continues
    // to move. Recheck that case only after a measured texture step, and
    // require a second independent displacement of comparable magnitude.
    const bool fixedCorner = previousTexture_ && ok && !links->adjacent.translation &&
                             std::abs(project(links->adjacent.local, {80, 60}).x - 80) < 2 &&
                             prior_(0, 2) > 8;
    PaperLink detail;
    if (full && (!ok || fixedCorner) && paperTexture(coarseNow, lastCoarse_, detail) &&
        (detail.local(0, 2) > 0 || (previousGood_ && prior_(0, 2) > 0)) &&
        (!fixedCorner || std::abs(detail.local(0, 2) - prior_(0, 2)) < prior_(0, 2) * .45)) {
      links->adjacent = detail;
      links->texture = true;
      ok = true;
    }
    if (full && !ok && dt > 0 && dt < 140000 &&
        (fieldGrain(coarseNow, lastCoarse_, links->adjacent, true) ||
         fieldGrain(coarseNow, lastCoarse_, links->adjacent, false)))
      ok = links->texture = true;
    const auto predictedTravel = velocity_ * dt;
    // Beyond two fields of parallel rules require another independently
    // measured span. No frame timing alone establishes a displacement.
    const bool parallel =
        upright && !rapid && !grain && !links->textureSpan && previousGood_ && dt > 0 && parallelInk(now, predictedTravel.x);
    // A tilted pass can sustain a large scale difference over several
    // frames. Use the previous map only to rectify the search area. No
    // motion is committed without fresh, spread-out reciprocal matches.
    if (!ok && upright && previousGood_ && !previousTexture_ && !parallel &&
        dt > 0 && dt < 30000 && std::abs(prior_(0, 0) - 1.) > .02) {
      PaperLink measured;
      measured.local = prior_;
      refineUpright(coarseNow, lastCoarse_, measured);
      if (measured.count >= 10 && project(measured.local, {40, 72}).x > 40) {
        links->adjacent = measured;
        ok = links->wideRecovered = true;
      }
    }
    // A fold can change the observed scale between two selected
    // exposures. Reacquire with independent upper/lower votes before
    // resorting to translation. The votes only seed the patch search.
    if (upright && !parallel && !validatedStep && corners.size() >= 10 &&
        (!ok || (!links->adjacent.translation && links->adjacent.count < 15 &&
                 !supportsUprightStep(coarseNow.data, lastCoarse_.data, links->adjacent.local)))) {
      H wide;
      if (wideSeed(now, last_, wide, true, native)) {
        PaperLink measured;
        if (estimate(now, last_, corners, measured, &wide, nullptr, true) &&
            measured.count >= 10 && (!ok || measured.count > links->adjacent.count) &&
            project(measured.local, {40, 72}).x > 40 &&
            cv::norm(project(measured.local, {40, 72}) - project(wide, {40, 72})) < 2 &&
            supportsUprightStep(coarseNow.data, lastCoarse_.data, measured.local)) {
          links->adjacent = measured;
          ok = links->wideRecovered = true;
        }
      }
    }
    if (upright && !ok)
      ok = uprightStep(now, last_, links->adjacent, false, native);
    bool usedSpan = false;
    if (upright && (!ok || parallel) && (previousGood_ || gapPending_) && ruleTravel_ < 3 * now.cols &&
        dt > 0) {
      PaperLink rule;
      bool verified = uprightRules(now, last_, predictedTravel, rule);
      if (!verified && !ok && next_ > 1 && parallel && ruleTravel_ > 0) {
        // One pitch can mimic the step for one frame. Measure from the
        // earlier reference and subtract the last measured displacement.
        const P centre(40, 72);
        const P prev = project(prior_, centre) - centre;
        PaperLink span;
        if (uprightRules(now, older_, predictedTravel + prev, span)) {
          const P step = project(span.local, centre) - centre - prev;
          if (step.x > 0 && cv::norm(step - predictedTravel) < std::max(1.5, .20 * predictedTravel.x)) {
            rule.local = H(1, 0, step.x, 0, 1, step.y, 0, 0, 1);
            rule.translation = true;
            verified = true;
            usedSpan = true;
          }
        }
      }
      if (verified && ruleTravel_ >= 2 * now.cols) {
        const P centre(40, 72);
        const P span = project(prior_ * rule.local, centre) - centre;
        PaperLink direct;
        verified = !usedSpan && uprightRules(now, older_, span, direct) &&
                   cv::norm(project(direct.local, centre) - centre - span) < .8;
      }
      if (verified) {
        ok = true;
        links->adjacent = rule;
        links->ruleTravel = rule.local(0, 2);
      }
    }
    if (!ok && upright && previousGood_ &&
        edgeInk(coarseNow, lastCoarse_, predictedTravel, stable_, links->adjacent, links->ruleTravel))
      ok = links->wideRecovered = true;
    if (!ok && upright && measureTable(coarseNow, lastCoarse_, links->adjacent)) {
      links->ruleTravel = links->adjacent.local(0, 2);
      ok = links->wideRecovered = true;
    }
    if (!ok && upright && previousGood_ && stable_ && dt > 0 && !parallel) {
      PaperLink recovered;
      double aperture = 0;
      // A wide column margin can leave only two narrow strips of ink.
      // Reacquire on the low-pass pair, rejecting aperture-only matches.
      // Verify the same centre travel independently on the raw bands.
      // Projective motion can magnify along travel twice as fast as
      // across it. Test both signs, never accumulate these trial scales.
      auto verify = [&](const H &step) {
        for (double t : {0., .02, -.02}) {
          H probe = step * H(1 + t, 0, -40 * t, 0, 1 + t / 2, -36 * t, 0, 0, 1);
          if (supportsUprightStep(coarseNow.data, lastCoarse_.data, probe))
            return true;
        }
        return false;
      };
      if (edgeInk(now, last_, predictedTravel, false, recovered, aperture) && verify(recovered.local)) {
        links->adjacent = recovered;
        ok = links->wideRecovered = true;
      }
    }
    // The full-field tracker runs on 160x120 detail while its coarse
    // measurements and stored links use 80x60. Rotated fields have already
    // been made upright. Keep every search in its own pixel coordinates.
    const double detailScale = full ? 2. : 1.;
    const P travel = predictedTravel / detailScale;
    const bool diagonal = !previousGood_ || std::abs(travel.y) > 4 || dt >= 30000 || contactLifts_;
    if (!ok && upright && !diagonal && paperTexture(coarseNow, lastCoarse_, detail, false, nullptr, native)) {
      links->adjacent = detail;
      ok = links->texture = true;
    }
    // Both the stationary-pattern check and the later recovery may
    // request the same pair with the same prediction. Cache successes
    // and failures for this pair only, keeping unguided searches separate.
    P guidedFlow;
    PaperLink guidedSheet;
    bool triedFlow = false, foundFlow = false, triedSheet = false, foundSheet = false;
    auto guidedMotion = [&](P &step) {
      if (!triedFlow) {
        foundFlow = contactFlow(coarseNow, lastCoarse_, &travel, guidedFlow);
        triedFlow = true;
      }
      if (foundFlow)
        step = guidedFlow;
      return foundFlow;
    };
    auto predictedTexture = [&] {
      if (!triedSheet) {
        foundSheet = paperTexture(coarseNow, lastCoarse_, guidedSheet, false, &travel);
        triedSheet = true;
      }
      return foundSheet;
    };
    // Stationary pattern noise can outvote the moving sheet when
    // ink leaves the field. Require both grain and independent reciprocal
    // patch support before overriding a near-zero corner measurement.
    if (upright && previousGood_ && dt > 0 && dt < 30000 &&
        travel.x > 4 && travel.x < 28 && std::abs(travel.y) < 8 &&
        (!ok || cv::norm(project(links->adjacent.local, {40, 72}) - P(40, 72)) < 1.)) {
      P flow;
      if (predictedTexture() && guidedMotion(flow) &&
          cv::norm(flow - P(guidedSheet.local(0, 2), guidedSheet.local(1, 2))) < 1.) {
        links->adjacent = guidedSheet;
        ok = links->texture = true;
      }
    }
    bool lifting = false;
    const bool glare = (full || upright) && !ok && strongReflection(coarseNow) && strongReflection(lastCoarse_);
    if (!ok && (full || upright) && dt > 0 && dt < 200000) {
      const bool guided = !glare && previousGood_ && dt < 30000 && travel.x > 3 &&
                          travel.x < 30 && std::abs(travel.y) < 17;
      P measured;
      if ((guided ? guidedMotion(measured) : contactFlow(coarseNow, lastCoarse_, nullptr, measured, false, glare)) ||
          (guided && std::abs(travel.y) > 4 && contactFlow(coarseNow, lastCoarse_, nullptr, measured))) {
        // Only two short, predominantly transverse steps may retreat as
        // the tip lifts. A horizontal return stroke is not supported.
        lifting = measured.x <= .5 && measured.x >= -8 && previousGood_ &&
                  dt < 30000 && next_ > 3 && contactLifts_ < 2 &&
                  std::abs(measured.y) > std::max(2., 1.4 * std::abs(measured.x)) &&
                  std::abs(prior_(0, 2)) < 9 * detailScale;
        if ((measured.x > .5 && (diagonal || std::abs(measured.y) > 4 || glare)) || lifting) {
          links->adjacent.translation = true;
          links->adjacent.count = 0;
          links->adjacent.local = H(1, 0, measured.x * detailScale, 0, 1, measured.y * detailScale, 0, 0, 1);
          ok = links->texture = true;
        }
      }
    }
    contactLifts_ = lifting ? contactLifts_ + 1 : 0;
    if (!ok && upright && diagonal && paperTexture(coarseNow, lastCoarse_, detail, false, nullptr, native)) {
      links->adjacent = detail;
      ok = links->texture = true;
    }
    if (ok && !rapid && !native && upright && !links->adjacent.translation && links->adjacent.count >= 6 &&
        links->adjacent.scaleChange())
      refineUpright(coarseNow, lastCoarse_, links->adjacent);
    if (!ok && upright && dt > 0 && dt < 30000) {
      const P hint = previousGood_ ? predictedTravel : P();
      if ((!previousGood_ || (hint.x > 3 && hint.x < 32 && std::abs(hint.y) < 9)) &&
          (previousGood_ ? predictedTexture() : paperTexture(coarseNow, lastCoarse_, detail, false, &hint))) {
        links->adjacent = previousGood_ ? guidedSheet : detail;
        ok = links->texture = true;
      }
    }
    if (!ok && upright && !glare && dt > 0 && dt < 30000) {
      auto recover = [&](const H &hint) {
        P delta;
        if (!edgeResidual(coarseNow, lastCoarse_, hint, delta) || cv::norm(delta) >= 3)
          return false;
        const P step = project(hint, {40, 72}) - P(40, 72) + delta;
        links->adjacent.translation = true;
        links->adjacent.count = 0;
        links->adjacent.local = H(1, 0, step.x, 0, 1, step.y, 0, 0, 1);
        return true;
      };
      ok = previousGood_ && recover(prior_);
      // A scan may start right on the corner of a table, without a prior.
      if (!ok && next_ <= 2) {
        cv::Point d;
        ok = coarse(coarseNow, lastCoarse_, d, false, true) && d.x > 5 && d.x < 32 &&
             recover(H(1, 0, d.x, 0, 1, d.y, 0, 0, 1));
      }
      links->wideRecovered = ok;
    }
    // A dark icon can monopolize the globally ranked corners while the
    // first letters enter at lower contrast. Re-measure weak features in
    // the overlapping region and require a separate two-frame observation.
    if (!ok && full && previousGood_ && !glare && !previousTexture_ && dt > 0 && dt < 40000 &&
        next_ >= 2 && ruleTravel_ == 0) {
      auto recover = [&](P d) {
        return recoverField(now, last_, older_, prior_, d, links->adjacent, links->skip);
      };
      const P previous = project(prior_, {80, 60}) - P(80, 60);
      ok = recover(predictedTravel) || (cv::norm(predictedTravel - previous) > .5 && recover(previous));
      links->wideRecovered = ok;
    }
    if (native && !ok && !glare && dt > 0 && dt < 50000 && !parallel &&
        contactOverlap(coarseNow, lastCoarse_, links->adjacent)) {
      ok = links->wideRecovered = true;
    }
    if (native && !ok && !glare && dt > 0 && dt < 40000 && previousGood_ &&
        !parallel && !darkUnprintedEdge(coarseNow)) {
      PaperLink measured;
      if (measureFibres(coarseNow,lastCoarse_,measured)) {
        links->adjacent = measured;
        links->wideRecovered = links->texture = ok = true;
      }
    }
    if (full && !glare && dt > 0 && dt < 50000 &&
        (!ok || links->texture || links->ruleTravel || (previousTexture_ && links->adjacent.count < 12) ||
         cv::norm(project(links->adjacent.local,{80,60}) - P(80,60)) < 2.)) {
      PaperLink measured;
      if (measureFibres(paper,lastPaper_,measured)) {
        links->adjacent = measured;
        fibre = true;
        links->ruleTravel = 0;
        links->wideRecovered = true;
        links->texture = true;
        ok = true;
      }
    }
    // A changing scale can lower a correlation score even on the
    // correct sheet. Only challenge a weak registration that contradicts
    // the recent measured travel. Motion alone never rejects a link.
    bool mismatch = false;
    if (ok && (full || upright) && previousGood_ && dt > 0 && !links->ruleTravel &&
        corners.size() >= 24 && links->adjacent.count < 9) {
      const H map = full ? down * links->adjacent.local * up : links->adjacent.local;
      const P centre(40, coarseNow.rows * .5);
      const double dx = project(map, centre).x - centre.x;
      if (travel.x > 3 && std::abs(dx - travel.x) > std::max(2., .20 * travel.x))
        mismatch = contradictoryPrint(coarseNow, lastCoarse_, map,
                                      stable_ && travel.x > .75 * coarseNow.cols &&
                                      dx < .5 * travel.x && links->texture);
    }
    gapPending_ = false;
    if (!ok || mismatch) {
      ok = false;
      if (!mismatch && (full || upright) && previousGood_ && stable_ &&
          f.sequence - previousSequence_ == 1 && dt > 0 &&
          dt <= 25000 && whiteOverlap(coarseNow, lastCoarse_, travel, native)) {
        links->gapUs = dt;
        links->gapStep = travel;
        gapPending_ = true;
      }
      links->adjacent.count = 0;
      links->reflection = glare;
      links->ambiguous = true;
    } else if (rapid && next_ > 1 && fast) {
      const auto step = full ? down * links->adjacent.local * up : links->adjacent.local;
      const H combined = lastStep * step;
      const auto evidence = stripSpan(coarseNow, olderCoarse_, combined);
      links->textureSpan = evidence == StripEvidence::Consistent;
      if (evidence == StripEvidence::Conflict) {
        ok = false;
        links->ambiguous = true;
        links->adjacent.count = 0;
      } else if (!links->textureSpan && project(combined, {0., centre.y}).x > 55) {
        // Too little common field across two advances. Verify BOTH
        // adjacent warps again on independent high-pass tiles instead.
        const cv::Mat middle = native ? ink(lastPaper_, lastCoarse_) : contactInk(lastCoarse_);
        const cv::Mat current = native ? ink(paper, coarseNow) : contactInk(coarseNow);
        verifiedOverlap = tiltedSpan(current, middle, step);
        links->overlapChecked = verifiedOverlap && (overlapVerified_ ||
            tiltedSpan(middle, native ? ink(olderPaper_, olderCoarse_) : contactInk(olderCoarse_), lastStep));
      }
    } else if (next_ > 1) {
      // A two-frame displacement can exceed the thumbnail search width.
      // Verify the composed motion with new bidirectional patch measurements.
      if (previousGood_) {
        auto chain = prior_ * links->adjacent.local;
        if (rapid && !links->skip.count)
          links->textureSpan = stripSpan(coarseNow, olderCoarse_, full ? down*chain*up : chain) ==
                               StripEvidence::Consistent;
        if (native && !links->textureSpan && !links->skip.count &&
            (previousFibre_ || fibre || std::abs(chain(0,0)-1.) > .10) &&
            tiltedSpan(ink(paper,coarseNow),ink(olderPaper_,olderCoarse_),chain))
          links->textureSpan = true;
        const bool narrow = upright && parallelInk(now, project(chain, {40, 72}).x - 40);
        const bool wideCheck = native || full || (uprightPaper && links->wideRecovered);
        if (!links->skip.count && (links->textureSpan || grain || narrow ||
            !(native ? estimate<2>(now, older_, corners, links->skip, &chain, nullptr, wideCheck)
                     : estimate(now, older_, corners, links->skip, &chain, nullptr, wideCheck))))
          links->skip.count = 0;
        // A translation at the top edge of a page is not the centre
        // travel under perspective. If it conflicts with independent
        // skip observations, remeasure this pair at full patch density.
        if (upright && links->adjacent.translation && !links->ruleTravel && !links->texture &&
            links->skip.count && !usedSpan) {
          if (chainVotes(chain, links->skip) * 2 < links->skip.count) {
            PaperLink corrected;
            const auto seed = prior_.inv() * links->skip.local;
            if (estimate(coarseNow, lastCoarse_, corners, corrected, &seed) && corrected.count >= 8 &&
                cv::norm(project(corrected.local, {40, 72}) - project(links->adjacent.local, {40, 72})) < 4 &&
                chainVotes(prior_ * corrected.local, links->skip) * 4 >= 3 * links->skip.count) {
              links->adjacent = corrected;
              chain = prior_ * corrected.local;
            }
          }
        }
        // Do not count the same older frame twice as independent evidence.
        // On the contact sensor a full template search is expensive. Keep
        // measured skip points authoritative; defer low-slope corroboration
        // until a window actually lacks independent two-step evidence.
        const P twoStep = native ? project(chain, {40, 72}) - P(40, 72) : P();
        const bool deferred = native && std::abs(twoStep.y) <= 7 &&
                              twoStep.x > 1.5 && twoStep.x < 51 && !usedSpan;
        if (upright && !deferred && !grain && !usedSpan && !links->skip.count && !links->textureSpan) {
          PaperLink measured;
          // Marginal corner support near a column border needs a finer
          // independent cross-frame check than a well-textured pair.
          const bool finer = native && links->adjacent.count && links->adjacent.count < 12;
          if (uprightStep(now, older_, measured, true, native, project(chain, {40, 72}).x - 40, finer) ||
              (narrow && uprightRules(now, older_, project(chain, {40, 72}) - P(40, 72), measured))) {
            const P centre(40, 72);
            links->textureSpan =
                cv::norm(project(chain, centre) - project(measured.local, centre)) < 1.35;
          }
        }
        if (deferred && !links->skip.count && !links->textureSpan)
          links->deferredContactSpan = links->contactSpanPending = true;
        if ((full || upright) && !deferred && !usedSpan && !links->skip.count && !links->textureSpan) {
          const P centre(40, now.rows / (2 * detailScale));
          const P step = project(full ? down * chain * up : chain, centre) - centre;
          // Reserve low-slope pairs for a sparse window. Recheck only when
          // the cheaper corner/rule measurements prove insufficient.
          links->contactSpanPending = std::abs(step.y) <= 7 && step.x > 1.5 && step.x < (full ? 40 : 51);
          if (std::abs(step.y) > 7 && std::abs(step.y) < 33 && step.x > 4 && step.x < 40 &&
              confirmContactSpan(coarseNow, olderCoarse_, step))
            links->textureSpan = true;
        }
        if (upright && !deferred && !usedSpan && (previousTexture_ || links->texture) &&
            !links->skip.count && !links->textureSpan) {
          PaperLink span;
          const P step = project(chain, {40, 72}) - P(40, 72);
          if (step.x > 4 && step.x < 39 && std::abs(step.y) < 8 &&
              paperTexture(coarseNow, olderCoarse_, span, true, &step, true))
            links->textureSpan = cv::norm(step - P(span.local(0, 2), span.local(1, 2))) < 1.35;
        }
        if ((full || upright) && !deferred && !links->skip.count && !links->textureSpan &&
            (previousTexture_ || links->texture)) {
          PaperLink measured;
          if (paperTexture(coarseNow, olderCoarse_, measured, upright, nullptr, native)) {
            const P centre(now.cols * .5, now.rows * .5);
            links->textureSpan = cv::norm(project(chain, centre) - project(measured.local, centre)) <=
                                 (full ? 2.6 : 1.35);
          }
        }
      } else if (!full && !estimate(now, older_, corners, links->skip)) {
        links->skip.count = 0;
      }
    }
    if (full && ok && previousGood_ && (previousFibre_ || fibre) &&
        !links->skip.count && !links->textureSpan) {
      links->textureSpan = fibreSpan(paper,olderPaper_,prior_ * links->adjacent.local);
    }
    stable_ = false;
    // A one-dimensional observation must not steer the next prediction.
    if (ok && dt > 0 &&
        ((full && !links->adjacent.translation) || (upright && !parallel && !links->ruleTravel))) {
      const P centre(now.cols / 2, now.rows / 2);
      P rate = (project(links->adjacent.local, centre) - centre) * (1. / dt);
      if ((full || upright) && previousGood_ && rate.x > 0 && lastRate_.x > 0 &&
          cv::norm(rate - lastRate_) < rate.x * .13 && cv::norm(rate - velocity_) < rate.x * .13)
        stable_ = true;
      lastRate_ = rate;
      velocity_ = previousGood_ ? velocity_ * .45 + rate * .55 : rate;
    } else
      lastRate_ = {};
    if (full || upright) {
      const bool onRule = upright ? links->ruleTravel > 0 : links->adjacent.translation;
      ruleTravel_ = ok && onRule ? ruleTravel_ + std::abs(links->adjacent.local(0, 2)) : 0;
    }
    if (native) {
      const auto &link = links->adjacent;
      const double dx = ok ? project(link.local,{40,72}).x - 40 : 0.;
      if (dx > 6 && link.count >= 6 && link.local(0,0) > .7 && link.local(0,0) < 1.3) {
        const double slope = (std::sqrt(link.local(0,0))-1.)/dx;
        contactSlope_ = contactSlope_ ? .7*contactSlope_ + .3*slope : slope;
      } else if (!ok || dx < 2)
        contactSlope_ = 0;
    }
    previousFibre_ = fibre;
    previousTexture_ = links->texture;
    previousGood_ = !links->ambiguous;
    if (previousGood_)
      prior_ = links->adjacent.local;
    if (full) {
      changeGrid(links->adjacent, down, up);
      changeGrid(links->skip, down, up);
    }
    f.links = std::move(links);
  }
  previousSequence_ = f.sequence;
  previousTime_ = f.timestamp;
  lastSweep_ = std::move(sweepDetail);
  overlapVerified_ = verifiedOverlap;
  olderPaper_ = std::move(lastPaper_);
  lastPaper_ = std::move(paper);
  olderCoarse_ = std::move(lastCoarse_);
  lastCoarse_ = std::move(coarseNow);
  older_ = std::move(last_);
  last_ = std::move(now);
  ++next_;
}

// Only the preprocessor may call this, before any held owner is published.
// Require consecutive source frames and two independent observations on
// the far side. No estimate at the start, at the tail or across a stall.
bool ImageMotion::finishGap(const std::vector<FramePtr> &held) {
  if (held.empty() || !held.front()->links || held.front()->links->gapUs <= 0)
    return true;
  const auto &first = *held.front();
  // Bound the look-ahead even when the far side contains only parallel
  // rules. Retain the original ambiguous link on any rejection.
  if (double(held.back()->timestamp) - double(first.timestamp) > 100000)
    return true;
  const auto &hint = *first.links;
  // The native field is sampled at half the sensor width. Account for
  // half a thumbnail pixel when comparing one frame to the prior, but
  // still require the two observations after the gap to agree normally.
  const double tolerance = std::max(.75, .12 * hint.gapStep.x);
  const double priorTolerance = tolerance + (!first.fullField() && first.rotation == Rotation::None ? .5 : 0.);
  P sum;
  unsigned measured = 0;
  for (unsigned i = 1; i < held.size(); ++i) {
    const auto &a = *held[i - 1], &b = *held[i];
    const double dt = double(b.timestamp) - double(a.timestamp);
    if (!b.links || b.links->ambiguous ||
        (first.fullField() && (b.links->adjacent.translation || b.links->adjacent.count < 8)) ||
        b.sequence - a.sequence != 1 || dt < hint.gapUs * .7 ||
        dt > hint.gapUs * 1.3)
      return true;
    const P centre(40, first.thumbnailHeight() * .5);
    const auto &map = b.links->adjacent.local;
    P step = (project(map, centre) - centre) * (hint.gapUs / dt);
    if (!std::isfinite(step.x) || !std::isfinite(step.y) ||
        cv::norm(step - hint.gapStep) > priorTolerance ||
        std::abs(map(1, 0) - map(0, 1)) > .05)
      return true;
    if (!b.links->ruleTravel) {
      if (measured && cv::norm(step - sum) > tolerance)
        return true;
      sum += step;
      ++measured;
    }
  }
  if (measured < 2)
    return held.size() >= 12;
  P d = .5 * (hint.gapStep + sum * (1. / measured));
  auto resolved = std::make_shared<PaperLinks>(first.budget);
  resolved->adjacent.local = H(1, 0, d.x, 0, 1, d.y, 0, 0, 1);
  resolved->adjacent.translation = true;
  resolved->estimated = true;
  held.front()->links = resolved;
  return true;
}

// The tip can settle on the first edge of an icon. A translation from
// that edge alone cannot capture yaw. The next exposure supplies an
// independent way to find the first step, never a substitute for measuring it.
bool ImageMotion::recheckStart(Frame &first, Frame &middle, Frame &last) {
  if (first.index || middle.index != 1 || last.index != 2 || !middle.links || !last.links ||
      first.fullField() || first.rotation != Rotation::None ||
      middle.links->estimated || last.links->estimated ||
      middle.timestamp <= first.timestamp || last.timestamp <= middle.timestamp ||
      double(last.timestamp) - first.timestamp > 100000)
    return false;
  if (middle.links->ambiguous || last.links->ambiguous) {
    // Both owners are still private to the preprocessor. Never infer
    // the first step from the speed of the next one. Measure both pairs
    // and require a separate direct match across the whole icon.
    if (!middle.budget || !last.budget || middle.links->reflection || last.links->reflection ||
        *middle.budget->reason(2 * sizeof(PaperLinks) + 1024 * 1024))
      return false;
    PaperLink a, b, across;
    if (!contactOverlap(middle.thumbnail(), first.thumbnail(), a) ||
        !contactOverlap(last.thumbnail(), middle.thumbnail(), b) ||
        !contactOverlap(last.thumbnail(), first.thumbnail(), across) ||
        chainVotes(a.local * b.local, across) * 10 < across.count * 9)
      return false;
    auto x = std::make_shared<PaperLinks>(middle.budget);
    auto y = std::make_shared<PaperLinks>(last.budget);
    x->adjacent = a;
    y->adjacent = b;
    y->skip = across;
    x->wideRecovered = y->wideRecovered = true;
    middle.links = x;
    last.links = y;
    return true;
  }
  const auto &left = middle.links->adjacent, &right = last.links->adjacent, &span = last.links->skip;
  if (!left.translation || right.count < 8 || span.count < 6 ||
      chainVotes(left.local * right.local, span) * 2 >= span.count)
    return false;
  const P centre(40, 72);
  const auto hint = span.local * right.local.inv();
  const P step = project(hint, centre) - centre;
  if (!(step.x >= 0 && step.x < 22 && std::abs(step.y) < 10 &&
        cv::norm(step - (project(left.local, centre) - centre)) < 3))
    return false;
  if (*middle.budget->reason(sizeof(PaperLinks) + std::size_t(first.width) * first.height * 40 + 512 * 1024))
    return false;
  // Use the original sensor samples for a narrow overlap. Six or
  // seven span matches must all agree and require extra local support.
  const auto small = rawToWork(first.width, first.height, Rotation::None, 80, 144);
  const H sensor = small.inv();
  PaperLink measured;
  std::vector<cv::Point2f> weak;
  for (bool raw : {true, false}) {
    if (!raw && span.count < 8)
      break;
    const auto now = raw ? middle.raw() : middle.thumbnail();
    const auto before = raw ? first.raw() : first.thumbnail();
    cv::goodFeaturesToTrack(now, weak, 160, .002, 3);
    const H seed = raw ? sensor * hint * small : hint;
    PaperLink candidate;
    if (!estimate(now, before, weak, candidate, &seed) ||
        candidate.count < (span.count < 8 ? 12u : 8u))
      continue;
    if (raw) {
      candidate.local = small * candidate.local * sensor;
      for (unsigned i = 0; i < candidate.count; ++i) {
        auto &m = candidate.matches[i];
        m.from = project(small, m.from);
        m.to = project(small, m.to);
      }
    }
    if (cv::norm(project(candidate.local, centre) - centre - step) <= 1.4 &&
        project(candidate.local, centre).x >= centre.x &&
        chainVotes(candidate.local * right.local, span) * 10 >= 9 * span.count) {
      measured = candidate;
      break;
    }
  }
  if (!measured.count)
    return false;
  auto resolved = std::make_shared<PaperLinks>(middle.budget);
  resolved->adjacent = measured;
  resolved->wideRecovered = true;
  middle.links = resolved;
  return true;
}

bool ImageMotion::measureSpan(const cv::Mat &now, const cv::Mat &before, const H &prediction,
                              PaperLink &link) {
  std::vector<cv::Point2f> corners;
  cv::goodFeaturesToTrack(now, corners, 40, .025, 8);
  return estimate(now, before, corners, link, &prediction, nullptr, true);
}

bool PaperLink::scaleChange() const {
  return std::abs(std::hypot(local(0, 1), local(1, 1)) - 1.) > .022 ||
         std::abs(std::hypot(local(0, 0), local(1, 0)) - 1.) > .022;
}

H PaperLink::rigidStep(int height) const {
  auto step = local;
  // The apparent magnification between views of a tilted sheet is largely
  // projective. Carry only centre displacement and rotation as a seed;
  // the joint fit estimates actual paper projection and scale.
  const P centre(40, height * .5), at = project(step, centre);
  const double angle = std::atan2(step(1, 0) - step(0, 1), step(0, 0) + step(1, 1));
  step(0, 0) = step(1, 1) = std::cos(angle);
  step(1, 0) = std::sin(angle);
  step(0, 1) = -step(1, 0);
  const P delta = at - project(step, centre);
  step(0, 2) += delta.x;
  step(1, 2) += delta.y;
  return up * step * down;
}

// The centre shift of a rule is only one component of the movement.
// On conflict, track the independent two-frame landmarks through the
// middle exposure. Reject a row jump, an aperture-only match or a real gap.
static bool verifyRuleChain(Frame &first, Frame &middle, Frame &last, ImageMotion::RuleFit &fit) {
  const auto &a = *middle.links, &b = *last.links;
  const bool contact = !last.fullField() && last.rotation == Rotation::None;
  if ((!contact && !a.adjacent.translation && !b.adjacent.translation) || a.estimated || b.estimated ||
      a.ambiguous || b.ambiguous || b.skip.count < 6 || !last.budget ||
      last.timestamp <= first.timestamp || double(last.timestamp) - first.timestamp > 100000 ||
      first.fullField() != last.fullField() || middle.fullField() != last.fullField() ||
      *last.budget->reason(2 * 1024 * 1024))
    return false;
  const P centre(40, last.thumbnailHeight() * .5);
  const H chain = a.adjacent.local * b.adjacent.local;
  if (!(cv::norm(project(chain, centre) - project(b.skip.local, centre)) < 3.0))
    return false;
  const auto detail = [](Frame &f) {
    if (f.fullField())
      return f.detail();
    cv::Mat m;
    if (f.rotation == Rotation::CounterClockwise90) {
      cv::Mat raw;
      resizeCamera(f.raw(), raw, 288, 160);
      cv::rotate(raw, m, cv::ROTATE_90_COUNTERCLOCKWISE);
    } else {
      resizeCamera(f.raw(), m, 160, 288);
    }
    return m;
  };
  for (Frame *f : {&first, &middle, &last})
    if (f->width <= 0 || f->height <= 0 || f->storage.size() < size_t(f->width) * f->height)
      return false;
  const cv::Mat x = detail(first), y = detail(middle), z = detail(last);
  auto match = [&](const cv::Mat &now, const cv::Mat &earlier, const PaperLink &prior,
                   const H &hint, H &map) {
    std::vector<cv::Point2f> points;
    cv::goodFeaturesToTrack(now, points, 128, .004, 4);
    for (const H &seed : {prior.local, hint}) {
      PaperLink measured;
      const H search = up * seed * down;
      if (!estimate(now, earlier, points, measured, &search) || measured.count < 8)
        continue;
      map = down * measured.local * up;
      const P step = project(map, centre) - centre;
      if (step.x < 0 || step.x > 42 ||
          cv::norm(project(map, centre) - project(prior.local, centre)) > (prior.translation ? 2.8 : 1.2))
        continue;
      if (prior.count && chainVotes(map, prior) * 4 < 3 * prior.count)
        continue;
      return true;
    }
    return false;
  };
  H left, right;
  if (!match(y, x, a.adjacent, b.skip.local * b.adjacent.local.inv(), left) ||
      !match(z, y, b.adjacent, left.inv() * b.skip.local, right))
    return false;
  if (chainVotes(left * right, b.skip) * 10 < 9 * b.skip.count)
    return false;
  PaperLink corrected;
  corrected.local = left;
  fit.first = corrected.rigidStep(last.thumbnailHeight());
  corrected.local = right;
  fit.second = corrected.rigidStep(last.thumbnailHeight());
  return true;
}

// Under perspective, a fit dominated by one side of a column can be
// accurate at its corners but drift across a second frame. Recheck both
// steps on unblurred, more widely spaced corners. The new chain must
// still agree with the original, independent two-frame observations.
static bool confirmColumnChain(Frame &first, Frame &middle, Frame &last) {
  const auto &a = middle.links->adjacent, &b = last.links->adjacent;
  const auto &span = last.links->skip;
  if (last.fullField() || last.rotation != Rotation::CounterClockwise90 ||
      a.count < 12 || b.count < 12 || span.count < 10 || middle.links->estimated ||
      last.links->estimated || !last.budget || *last.budget->reason(512 * 1024))
    return false;
  auto remeasure = [](const cv::Mat &now, const cv::Mat &before, const PaperLink &old, PaperLink &fresh) {
    const P centre(40, now.rows * .5);
    return ImageMotion::measureSpan(now, before, old.local, fresh) && fresh.count >= 10 &&
           cv::norm(project(fresh.local, centre) - project(old.local, centre)) < 1.2 &&
           chainVotes(fresh.local, old) * 4 >= 3 * old.count;
  };
  PaperLink left, right;
  return remeasure(middle.thumbnail(), first.thumbnail(), a, left) &&
         remeasure(last.thumbnail(), middle.thumbnail(), b, right) &&
         chainVotes(left.local * right.local, span) * 10 >= 9 * span.count;
}

// A pair of translations through a ruled margin can still have a
// well-distributed, directly measured span across the entire pair.
bool ImageMotion::anchoredSpan(const PaperLinks &a, const PaperLinks &b) {
  if (a.estimated || b.estimated || a.ambiguous || b.ambiguous ||
      !(a.ruleTravel && b.ruleTravel) || b.skip.count < 8)
    return false;
  return chainVotes(a.adjacent.local * b.adjacent.local, b.skip) * 10 >= 9 * b.skip.count;
}

bool ImageMotion::propose(const std::vector<FramePtr> &frames, std::vector<Pose> &out,
                          Fallback *reason, SpanChecks *checks) {
  if (reason)
    *reason = Fallback::MissingLink;
  if (frames.size() < 2 || frames.size() > 32)
    return false;
  H h = H::eye(); // local origin only, never used to fill a missing relation
  std::vector<Pose> poses{{frames.front()->index, h}};
  unsigned checked = 0;
  for (unsigned i = 1; i < frames.size(); ++i) {
    const auto &links = frames[i]->links;
    if (!links || links->ambiguous || frames[i]->index != poses.back().index + 1)
      return false;
    H step = links->adjacent.rigidStep(frames[i]->thumbnailHeight());
    if (i > 1 && (links->textureSpan || links->overlapChecked) && !links->skip.count)
      ++checked;
    if (i > 1 && links->skip.count) {
      const auto chain = frames[i - 1]->links->adjacent.local * links->adjacent.local;
      const unsigned agree = chainVotes(chain, links->skip);
      if (agree * 2 < links->skip.count) {
        int8_t local = 0;
        RuleFit localFit;
        const auto slot = frames[i]->index % 32;
        auto &verified = checks ? checks->evidence[slot] : local;
        auto &fit = checks ? checks->ruleFits[slot] : localFit;
        if (!verified) {
          auto &x = *frames[i - 2], &y = *frames[i - 1], &z = *frames[i];
          if (y.links->adjacent.translation || links->adjacent.translation ||
              (!z.fullField() && z.rotation == Rotation::None))
            verified = verifyRuleChain(x, y, z, fit) ? 2 : -1;
          else
            verified = confirmColumnChain(x, y, z) ? 1 : -1;
        }
        if (verified == 2) {
          // Use the new observations for the local pose seed. Published
          // links and the frozen overlap in the metric solver stay intact.
          poses.back().work = h = poses[i - 2].work * fit.first;
          step = fit.second;
        }
        if (verified < 0) {
          if (reason)
            *reason = Fallback::Conflict;
          return false;
        }
        ++checked;
      } else if (agree * 4 >= links->skip.count * 3)
        ++checked;
    }
    h = h * step;
    poses.push_back({frames[i]->index, h});
  }
  // Rectangular tables can have good adjacent links but few shared
  // corners across two fast steps. Verify the original two-apart
  // thumbnails directly, independently of the intermediate frame.
  // Start at the newest pair and stop as soon as the usual quorum is met.
  for (unsigned i = frames.size(); checked * 2 < frames.size() - 2 && i > 2;) {
    --i;
    const auto &link = *frames[i]->links;
    const auto &prior = *frames[i - 1]->links;
    if (!link.contactSpanPending || link.estimated || prior.estimated || link.skip.count || link.textureSpan)
      continue;
    int8_t local = 0;
    auto &evidence = checks ? checks->evidence[frames[i]->index % checks->evidence.size()] : local;
    if (!evidence) {
      const P centre(40, frames[i]->thumbnailHeight() * .5);
      const H chain = prior.adjacent.local * link.adjacent.local;
      const P step = project(chain, centre) - centre;
      // This is an optional second pass. Under pressure keep the
      // ordinary sparse result and its recoverable frame owners.
      if (*frames[i]->budget->reason(512 * 1024))
        break;
      const auto now = frames[i]->thumbnail(), older = frames[i - 2]->thumbnail();
      P residual;
      bool verified = (prior.ruleTravel || link.ruleTravel) && confirmRuleSpan(now, older, step);
      if (!verified && link.deferredContactSpan) {
        const P origin(40, 72);
        cv::Mat a, b;
        contactBlur(now, a);
        contactBlur(older, b);
        PaperLink span;
        const bool fine = link.adjacent.count && link.adjacent.count < 12;
        if (frames[i]->grainStep.x <= 0 &&
            (uprightStep(a, b, span, true, true, step.x, fine) ||
             (parallelInk(a, step.x) && uprightRules(a, b, step, span))))
          verified = cv::norm(step - (project(span.local, origin) - origin)) < 1.35;
        if (!verified && (prior.texture || link.texture)) {
          if (step.x > 4 && step.x < 39 && paperTexture(now, older, span, true, &step, true))
            verified = cv::norm(step - project(span.local, origin) + origin) < 1.35;
          if (!verified && paperTexture(now, older, span, true, nullptr, true))
            verified = cv::norm(step - project(span.local, origin) + origin) <= 1.35;
        }
      }
      if (!verified)
        verified = step.x > 4 && ((step.x < 40 && confirmContactSpan(now, older, step)) ||
                                 (now.rows == 144 && edgeResidual(now, older, chain, residual) &&
                                  cv::norm(residual) < 1.35));
      // At slow forward speeds a fixed lamp feature can win a tile vote.
      // Resolve a short span only with fresh bidirectional point matches.
      if (!verified && step.x > 1.5 && step.x <= 4) {
        PaperLink span;
        verified = measureSpan(now, older, chain, span) && span.count >= 9 &&
                   chainVotes(chain, span) * 4 >= 3 * span.count &&
                   cv::norm(project(span.local, centre) - centre - step) < .7;
      }
      evidence = verified ? 1 : -1;
    }
    checked += evidence > 0;
  }
  if (checked * 2 < frames.size() - 2) {
    if (reason)
      *reason = Fallback::Sparse;
    return false;
  }
  out.swap(poses);
  return true;
}

std::vector<Pose> ImageMotion::localModel(const std::vector<y07::DecodedFrame> &decoded, unsigned valid,
                                          std::uint64_t start, const Frame &frame) {
  WindowGeometry local;
  auto poses = local.consume(0, decoded, valid, true);
  if (frame.fullField()) {
    // Conjugate the network prediction back into the full 160x120 field.
    // Offsets and half-pixel origins matter for rotation, even for a nearly
    // centred calibration. Translation alone only needs the scale ratio.
    const auto &r = frame.modelField;
    const auto full = rawToWork(frame.width, frame.height, Rotation::None, 160, 120);
    const auto model =
        rawToWork(r.width, r.height, Rotation::None) * H(1, 0, -r.x, 0, 1, -r.y, 0, 0, 1);
    const auto toFull = full * model.inv(), toModel = toFull.inv();
    GeometryQuality network;
    for (auto &pose : poses) {
      // The predicted quadrilateral describes the 5:9 network crop only.
      // Validate it on that domain. Extrapolating its projective denominator
      // to the sensor corners can put the horizon inside the full field.
      if (network.accept(pose.work, nullptr, frame.budget))
        throw std::runtime_error("invalid_network_geometry");
      const auto &h = pose.work;
      const auto &d = decoded.at(pose.index);
      if (d.x2 == 0 && d.x3 == 0 && d.y2 == 0 && d.y3 == 0) {
        pose.work = toFull * h * toModel;
        continue;
      }
      const P centre(80, 144), at = project(h, centre);
      // The model's left edge encodes the observed rotation and scale.
      // Carry these with the centre displacement, leaving perspective to
      // the full-field correspondences in the window solver.
      const P axis = (project(h, {0, 288}) - project(h, {0, 0})) * (1. / 288.);
      const H seed(axis.y, axis.x, at.x - axis.y * centre.x - axis.x * centre.y, -axis.x, axis.y,
                   at.y + axis.x * centre.x - axis.y * centre.y, 0, 0, 1);
      pose.work = toFull * seed * toModel;
    }
  }
  for (auto &pose : poses)
    pose.index += start;
  return poses;
}
} // namespace pen::stream
