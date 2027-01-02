#include "metric_motion.hpp"
#include "image_motion.hpp"
#include "binary_features.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <numeric>
#include <opencv2/imgproc.hpp>
#include <random>
#include <stdexcept>

namespace pen::stream {
namespace {
using V = cv::Point2d;
using H = cv::Matx33d;
// Model pixel centres -> normalized camera field, then back to existing
// double-resolution work coordinates. These are image units, not UI dimensions.
const H N(1. / 80, 0, -.5, 0, 1. / 80, -.9, 0, 0, 1), Ni = N.inv(), up(2, 0, .5, 0, 2, .5, 0, 0, 1),
                                                      down = up.inv();
V proj(const H &h, V p) {
  auto q = h * cv::Vec3d(p.x, p.y, 1);
  return {q[0] / q[2], q[1] / q[2]};
}
V rot(double a, V p) { return {cos(a) * p.x - sin(a) * p.y, sin(a) * p.x + cos(a) * p.y}; }
struct Motion {
  double a = 0, x = 0, y = 0, scale = 0;
};
using Camera = std::array<double, 4>;
// Translation-heavy scans weakly observe the metric camera basis. Retain its
// calibrated prior rather than fitting anisotropy/shear to noisy text corners;
// distributed image evidence can still change the projection (no hard clamp).
constexpr double CameraPriorWeight = .2;
H camera(const Camera &c) { return {exp(c[2]), c[3], 0, 0, exp(-c[2]), 0, c[0], c[1], 1}; }
Motion rigid(const std::array<V, 5> &a, const std::array<V, 5> &b) {
  V ac, bc;
  for (int i = 0; i < 5; i++) {
    ac += a[i] * .2;
    bc += b[i] * .2;
  }
  double co = 0, si = 0;
  for (int i = 0; i < 5; i++) {
    auto x = a[i] - ac, y = b[i] - bc;
    co += x.dot(y);
    si += x.x * y.y - x.y * y.x;
  }
  double t = atan2(si, co);
  auto d = bc - rot(t, ac);
  return {t, d.x, d.y};
}
const std::array<V, 5> grid{{{0, 0}, {79, 0}, {0, 143}, {79, 143}, {40, 72}}};
struct Edge {
  int i, j;
  std::vector<V> a, b;
  bool line = false;
};
struct State {
  Camera c;
  std::array<Motion, 32> m;
  // A later window may update the paper projection, but the already painted
  // overlap must retain its full transform rather than a reinterpreted pose.
  unsigned fixedGeometry = 0;
  std::array<H, 8> anchors{
      {H::eye(), H::eye(), H::eye(), H::eye(), H::eye(), H::eye(), H::eye(), H::eye()}};
};
H frameTransform(const State &s, int i) {
  if (unsigned(i) < s.fixedGeometry)
    return s.anchors.at(i);
  const auto &m = s.m[i];
  const double k = exp(m.scale), c = k * cos(m.a), n = k * sin(m.a);
  return H(c, -n, m.x, n, c, m.y, 0, 0, 1) * camera(s.c);
}
V world(const State &s, int i, V p) { return proj(frameTransform(s, i), p); }
struct Obs {
  int type, i, j, k = 0;
  V a[2], b[2];
  double scaleWeight = .04, cameraWeight = CameraPriorWeight;
  // A detected rule lives in one view, a shared baseline ties two.
  bool axis() const { return type == 6 || type == 7; }
  int axisStart() const { return type == 6 ? i : j; }
};
// Fit one common scan-local camera and SE(2) base motion. Native-resolution
// refinement also resolves small observed scale changes with a scale prior. Old overlap poses
// are constants. Soft-L1 rejects observations, never source frames; the normal
// GeometryQuality gate still runs before every canvas write.
struct Solver {
  bool hybrid = false;
  bool hasPaperAxis = false;
  bool upright = false, nativePortrait = false;
  std::vector<Obs> headings;
  unsigned iterations = 0;
  Camera initial;
  H gauge;
  bool initialized = false;
  std::array<Motion, 8> frozen{};
  std::array<H, 8> frozenGeometry;
  static Motion delta(const Camera &c, const H &a, const H &b) {
    std::array<V, 5> x, y;
    auto p = camera(c), t = a.inv() * b;
    for (int k = 0; k < 5; k++) {
      x[k] = proj(p, proj(N, grid[k]));
      y[k] = proj(p, proj(N, proj(t, grid[k])));
    }
    return rigid(x, y);
  }
  static double wrap(double a) { return atan2(sin(a), cos(a)); }
  static std::array<double, 4> residual(const Obs &o, const State &s, const std::array<H, 32> &raw,
                                        Camera initial) {
    std::array<double, 4> r{};
    if (o.axis()) {
      r[0] = (world(s, o.i, o.a[1]) - world(s, o.axisStart(), o.a[0])).dot(o.b[0]);
      return r;
    }
    if (o.type == 4) {
      r[0] = o.scaleWeight * s.m[o.i].scale;
      return r;
    }
    if (o.type == 2) {
      r[0] = (s.c[o.k] - initial[o.k]) * o.cameraWeight;
      return r;
    }
    if (o.type == 3) {
      auto d = delta(s.c, raw[o.j], raw[o.i]);
      auto &m = s.m[o.i];
      auto &p = s.m[o.j];
      auto t = rot(-p.a, V(m.x - p.x, m.y - p.y));
      r[0] = .05 * wrap(m.a - p.a - d.a);
      r[1] = .1 * (t.x - d.x);
      r[2] = .1 * (t.y - d.y);
      return r;
    }
    auto a = world(s, o.i, o.a[0]), b = world(s, o.j, o.b[0]);
    if (o.type == 0 || o.type == 5) {
      const double weight = o.type == 5 ? .03 : 1.;
      r[0] = weight * (a.x - b.x);
      r[1] = weight * (a.y - b.y);
      return r;
    }
    auto a1 = world(s, o.i, o.a[1]), b1 = world(s, o.j, o.b[1]);
    auto va = a1 - a, vb = b1 - b;
    double na = cv::norm(va), nb = cv::norm(vb);
    if (na < 1e-8 || nb < 1e-8) {
      r.fill(1e6);
      return r;
    }
    V an(-va.y / na, va.x / na), bn(-vb.y / nb, vb.x / nb);
    r = {.35 * (a - b).dot(bn), .35 * (a1 - b).dot(bn), .35 * (b - a).dot(an),
         .35 * (b1 - a).dot(an)};
    return r;
  }
  // One camera/motion evaluation per iteration. Analytic image Jacobians avoid
  // rebuilding State and recomputing exp/sin/inverses for every scalar column.
  struct Evaluation {
    const State &state;
    H paper;
    double ek, emk;
    std::array<double, 32> co{}, sn{};
    std::array<Motion, 32> priors{};
    std::array<std::array<Motion, 4>, 32> cameraPriors{};
    Evaluation(const State &s, const std::array<H, 32> &raw, int count, bool derivatives)
        : state(s), paper(camera(s.c)), ek(exp(s.c[2])), emk(exp(-s.c[2])) {
      for (int i = 0; i < count; ++i) {
        co[i] = cos(s.m[i].a) * exp(s.m[i].scale);
        sn[i] = sin(s.m[i].a) * exp(s.m[i].scale);
      }
      for (int i = 1; i < count; ++i) {
        priors[i] = delta(s.c, raw[i - 1], raw[i]);
        if (derivatives)
          for (int k = 0; k < 4; ++k) {
            auto c = s.c;
            c[k] += 1e-6;
            auto d = delta(c, raw[i - 1], raw[i]);
            cameraPriors[i][k] = {wrap(d.a - priors[i].a) / 1e-6, (d.x - priors[i].x) / 1e-6,
                                  (d.y - priors[i].y) / 1e-6};
          }
      }
    }
    V turn(int i, V p) const { return {co[i] * p.x - sn[i] * p.y, sn[i] * p.x + co[i] * p.y}; }
    V point(int i, V p) const {
      return unsigned(i) < state.fixedGeometry
                 ? proj(state.anchors[i], p)
                 : turn(i, proj(paper, p)) + V(state.m[i].x, state.m[i].y);
    }
    V derivative(int i, V p, int parameter, int fixed, bool fitcam, int width) const {
      if (unsigned(i) < state.fixedGeometry)
        return {};
      if (fitcam && parameter < 4) {
        double z = 1 + state.c[0] * p.x + state.c[1] * p.y;
        auto q = proj(paper, p);
        V d;
        switch (parameter) {
        case 0:
          d = q * (-p.x / z);
          break;
        case 1:
          d = q * (-p.y / z);
          break;
        case 2:
          d = {ek * p.x / z, -emk * p.y / z};
          break;
        default:
          d = {p.y / z, 0};
        }
        return turn(i, d);
      }
      int k = parameter - (fitcam ? 4 : 0);
      if (fixed + k / width != i)
        return {};
      if (k % width == 0) {
        auto q = turn(i, proj(paper, p));
        return {-q.y, q.x};
      }
      if (k % width == 3)
        return turn(i, proj(paper, p));
      return k % width == 1 ? V(1, 0) : V(0, 1);
    }
    std::array<double, 4> get(const Obs &o, Camera initial) const {
      std::array<double, 4> r{};
      if (o.axis()) {
        r[0] = (point(o.i, o.a[1]) - point(o.axisStart(), o.a[0])).dot(o.b[0]);
        return r;
      }
      if (o.type == 4) {
        r[0] = o.scaleWeight * state.m[o.i].scale;
        return r;
      }
      if (o.type == 2) {
        r[0] = (state.c[o.k] - initial[o.k]) * o.cameraWeight;
        return r;
      }
      if (o.type == 3) {
        auto d = priors[o.i];
        auto m = state.m[o.i], p = state.m[o.j];
        auto t = rot(-p.a, V(m.x - p.x, m.y - p.y));
        return {.05 * wrap(m.a - p.a - d.a), .1 * (t.x - d.x), .1 * (t.y - d.y), 0};
      }
      auto a = point(o.i, o.a[0]), b = point(o.j, o.b[0]);
      if (o.type == 0 || o.type == 5) {
        double w = o.type == 5 ? .03 : 1;
        return {w * (a.x - b.x), w * (a.y - b.y), 0, 0};
      }
      auto a1 = point(o.i, o.a[1]), b1 = point(o.j, o.b[1]);
      auto da = a1 - a, db = b1 - b;
      double na = cv::norm(da), nb = cv::norm(db);
      if (na < 1e-8 || nb < 1e-8) {
        r.fill(1e6);
        return r;
      }
      V an(-da.y / na, da.x / na), bn(-db.y / nb, db.x / nb);
      return {.35 * (a - b).dot(bn), .35 * (a1 - b).dot(bn), .35 * (b - a).dot(an),
              .35 * (b1 - a).dot(an)};
    }
    void jacobian(const Obs &o, const int *ks, int used, int fixed, bool fitcam, double jac[4][12],
                  int width = 3) const {
      if (o.axis()) {
        for (int p = 0; p < used; ++p) {
          const auto delta = derivative(o.i, o.a[1], ks[p], fixed, fitcam, width) -
                             derivative(o.axisStart(), o.a[0], ks[p], fixed, fitcam, width);
          jac[0][p] = delta.dot(o.b[0]);
        }
        return;
      }
      if (o.type == 4) {
        for (int p = 0; p < used; ++p) {
          int k = ks[p] - (fitcam ? 4 : 0);
          jac[0][p] = k >= 0 && fixed + k / width == o.i && k % width == 3 ? o.scaleWeight : 0;
        }
        return;
      }
      if (o.type == 2) {
        for (int p = 0; p < used; ++p)
          jac[0][p] = ks[p] == o.k ? o.cameraWeight : 0;
        return;
      }
      if (o.type == 3) {
        auto d = V(state.m[o.i].x - state.m[o.j].x, state.m[o.i].y - state.m[o.j].y);
        auto t = rot(-state.m[o.j].a, d);
        for (int p = 0; p < used; ++p) {
          int k = ks[p];
          if (fitcam && k < 4) {
            auto v = cameraPriors[o.i][k];
            jac[0][p] = -.05 * v.a;
            jac[1][p] = -.1 * v.x;
            jac[2][p] = -.1 * v.y;
            continue;
          }
          k -= fitcam ? 4 : 0;
          int frame = fixed + k / width;
          double sign = frame == o.i ? 1 : -1;
          if (k % width == 0) {
            jac[0][p] = .05 * sign;
            if (frame == o.j) {
              jac[1][p] = .1 * t.y;
              jac[2][p] = -.1 * t.x;
            }
          } else {
            auto v = rot(-state.m[o.j].a, k % width == 1   ? V(sign, 0)
                                          : k % width == 2 ? V(0, sign)
                                                           : V());
            jac[1][p] = .1 * v.x;
            jac[2][p] = .1 * v.y;
          }
        }
        return;
      }
      if (o.type == 0 || o.type == 5) {
        // Point observations dominate the fit. Project each endpoint
        // once, then fill the camera columns and its own pose block.
        auto fill = [&](int i, V p, double sign) {
          if (unsigned(i) < state.fixedGeometry)
            return;
          auto projected = proj(paper, p);
          auto q = turn(i, projected);
          auto put = [&](int col, V d) {
            jac[0][col] += sign * d.x;
            jac[1][col] += sign * d.y;
          };
          if (fitcam) {
            const double z = 1 + state.c[0] * p.x + state.c[1] * p.y;
            put(0, turn(i, projected * (-p.x / z)));
            put(1, turn(i, projected * (-p.y / z)));
            put(2, turn(i, {ek * p.x / z, -emk * p.y / z}));
            put(3, turn(i, {p.y / z, 0}));
          }
          if (i < fixed)
            return;
          const int key = (fitcam ? 4 : 0) + (i - fixed) * width;
          for (int col = fitcam ? 4 : 0; col < used; ++col) {
            if (ks[col] != key)
              continue;
            put(col, {-q.y, q.x});
            put(col + 1, {1, 0});
            put(col + 2, {0, 1});
            if (width == 4)
              put(col + 3, q);
            break;
          }
        };
        const double weight = o.type == 5 ? .03 : 1.;
        fill(o.i, o.a[0], weight);
        fill(o.j, o.b[0], -weight);
        return;
      }
      auto a = point(o.i, o.a[0]), b = point(o.j, o.b[0]);
      V a1, b1, an, bn, da, db;
      double la = 1, lb = 1;
      if (o.type == 1) {
        a1 = point(o.i, o.a[1]);
        b1 = point(o.j, o.b[1]);
        da = a1 - a;
        db = b1 - b;
        la = cv::norm(da);
        lb = cv::norm(db);
        if (la < 1e-8 || lb < 1e-8)
          return;
        an = {-da.y / la, da.x / la};
        bn = {-db.y / lb, db.x / lb};
      }
      for (int p = 0; p < used; ++p) {
        int k = ks[p];
        auto va = derivative(o.i, o.a[0], k, fixed, fitcam, width),
             vb = derivative(o.j, o.b[0], k, fixed, fitcam, width);
        auto va1 = derivative(o.i, o.a[1], k, fixed, fitcam, width),
             vb1 = derivative(o.j, o.b[1], k, fixed, fitcam, width), dva = va1 - va, dvb = vb1 - vb;
        auto dna = (V(-dva.y, dva.x) - an * (da.dot(dva) / la)) / la;
        auto dnb = (V(-dvb.y, dvb.x) - bn * (db.dot(dvb) / lb)) / lb;
        jac[0][p] = .35 * ((va - vb).dot(bn) + (a - b).dot(dnb));
        jac[1][p] = .35 * ((va1 - vb).dot(bn) + (a1 - b).dot(dnb));
        jac[2][p] = .35 * ((vb - va).dot(an) + (b - a).dot(dna));
        jac[3][p] = .35 * ((vb1 - va).dot(an) + (b1 - a).dot(dna));
      }
    }
  };
  static int dims(int type) {
    return (type == 0 || type == 5)                             ? 2
           : type == 1                                          ? 4
           : (type == 2 || type == 4 || type == 6 || type == 7) ? 1
                                                                : 3;
  }
  static double &parameter(State &s, int k, int fixed, bool fitcam, int width = 3) {
    if (fitcam && k < 4)
      return s.c[k];
    int p = k - (fitcam ? 4 : 0);
    auto &m = s.m[fixed + p / width];
    return p % width == 0 ? m.a : p % width == 1 ? m.x : p % width == 2 ? m.y : m.scale;
  }
  static bool valid(const State &s) {
    auto c = s.c;
    if (!std::all_of(c.begin(), c.end(), [](double v) { return std::isfinite(v); }) ||
        std::abs(c[0]) >= .8 || std::abs(c[1]) >= .4 || std::abs(c[2]) >= .8 ||
        std::abs(c[3]) >= 1.5)
      return false;
    for (auto p : grid) {
      auto q = N * cv::Vec3d(p.x, p.y, 1);
      if (c[0] * q[0] + c[1] * q[1] + 1 < .12)
        return false;
    }
    return true;
  }
  static double cost(const State &s, const std::vector<Obs> &obs, const std::array<H, 32> &raw,
                     Camera init, int count) {
    Evaluation eval(s, raw, count, false);
    double sum = 0;
    for (auto &o : obs) {
      auto r = eval.get(o, init);
      for (int d = 0; d < dims(o.type); d++)
        sum += .006 * .006 * (sqrt(1 + (r[d] / .006) * (r[d] / .006)) - 1);
    }
    return sum;
  }
  // Eliminate poses in scan order, then the four shared camera terms.
  // Determine the skyline from the actual lower triangle, so long links
  // and paper headings are retained even when they span a whole window.
  static bool contactSolve(cv::Mat &a, const cv::Mat &b, cv::Mat &step, int cameraTerms) {
    const int n = a.rows;
    std::array<int, 32 * 4 + 4> start;
    CV_Assert(n <= int(start.size()));
    auto index = [&](int k) { return k < n - cameraTerms ? k + cameraTerms : k - (n - cameraTerms); };
    step.create(n, 1, CV_64F);
    auto *x = step.ptr<double>();
    // Use the symmetric upper triangle for the camera couplings. Move
    // the rows into pose-first order in-place, one row at a time.
    for (int i = 0; i < n; ++i) {
      auto *row = a.ptr<double>(index(i));
      if (cameraTerms) {
        // Only the camera rows need their coefficients at the far end.
        // The pose rows never use the upper-right block during elimination.
        std::array<double, 4> camera;
        if (i >= n - cameraTerms)
          std::copy_n(row, cameraTerms, camera.begin());
        std::memmove(row, row + cameraTerms, (n - cameraTerms) * sizeof(double));
        if (i >= n - cameraTerms)
          std::copy_n(camera.begin(), cameraTerms, row + n - cameraTerms);
      }
      start[i] = 0;
      while (start[i] < i && row[start[i]] == 0)
        ++start[i];
      double v = b.at<double>(index(i));
      for (int j = start[i]; j <= i; ++j) {
        const auto *prior = a.ptr<double>(index(j));
        double d = row[j];
        for (int k = std::max(start[i], start[j]); k < j; ++k)
          d -= row[k] * prior[k];
        if (j < i) {
          row[j] = d * prior[j];
          v -= row[j] * x[index(j)];
        } else {
          if (!(d > 0) || !std::isfinite(d))
            return false;
          row[i] = 1. / std::sqrt(d);
          x[index(i)] = v * row[i];
        }
      }
    }
    for (int i = n - 1; i >= 0; --i) {
      const auto *row = a.ptr<double>(index(i));
      const double v = (x[index(i)] *= row[i]);
      for (int j = start[i]; j < i; ++j)
        x[index(j)] -= v * row[j];
    }
    return true;
  }

  void optimize(State &s, std::vector<Edge> &edges, const std::array<H, 32> &raw, int count,
                int fixed, bool fitcam, bool precision = false) {
    const int width = precision ? 4 : 3;
    int size = (fitcam ? 4 : 0) + width * (count - fixed);
    std::vector<Obs> obs;
    if (precision)
      obs = headings;
    for (auto &e : edges) {
      if (e.line) {
        Obs o{};
        o.type = 1;
        o.i = e.i;
        o.j = e.j;
        for (int k = 0; k < 2; k++) {
          o.a[k] = e.a[k];
          o.b[k] = e.b[k];
        }
        obs.push_back(o);
      } else
        for (unsigned k = 0; k < e.a.size(); k++) {
          if (!precision && e.a.size() >= 5 && k % 5 == 0)
            continue;
          Obs o{};
          o.i = e.i;
          o.j = e.j;
          o.a[0] = e.a[k];
          o.b[0] = e.b[k];
          obs.push_back(o);
        }
    }
    if (fitcam)
      for (int k = 0; k < 4; k++) {
        Obs o{};
        o.type = 2;
        // A narrow upright observation of a single text column poorly
        // constrains anisotropy and shear. Retain a stronger, soft prior
        // while allowing perspective, yaw and real magnification changes.
        if (upright)
          o.cameraWeight = k >= 2 ? 2. : 0.7;
        o.k = k;
        obs.push_back(o);
      }
    for (int i = 1; i < count; i++) {
      if (unsigned(i) <= s.fixedGeometry) {
        if (unsigned(i) == s.fixedGeometry) {
          const auto relative = N * raw[i - 1].inv() * raw[i] * Ni;
          for (auto g : grid) {
            Obs o{};
            // This is a weak model prior at the boundary, not an image match.
            o.type = 5;
            o.i = i;
            o.j = i - 1;
            o.a[0] = proj(N, g);
            o.b[0] = proj(relative, o.a[0]);
            obs.push_back(o);
          }
        }
        continue;
      }
      Obs o{};
      o.type = 3;
      o.i = i;
      o.j = i - 1;
      obs.push_back(o);
    }
    if (precision)
      for (int i = fixed; i < count; ++i) {
        Obs o{};
        // A contact scanner has a nearly fixed working distance. A soft
        // prior prevents unconstrained scale drift along parallel lines.
        if (hybrid) o.scaleWeight = .25;
        o.type = 4;
        o.i = i;
        obs.push_back(o);
      }
    double lambda = 1e-3, current = cost(s, obs, raw, initial, count);
    cv::Mat A(size, size, CV_64F), b(size, 1, CV_64F), step;
    for (int it = 0; it < 120; it++) {
      ++iterations;
      Evaluation eval(s, raw, count, fitcam);
      A.setTo(0);
      b.setTo(0);
      for (auto &o : obs) {
        int nd = dims(o.type), ks[12], used = 0;
        if (fitcam) {
          if (o.type == 2)
            ks[used++] = o.k;
          else
            for (int k = 0; k < 4; k++)
              ks[used++] = k;
        }
        if (o.type == 4) {
          ks[used++] = (fitcam ? 4 : 0) + width * (o.i - fixed) + 3;
        } else if (o.type != 2) {
          for (int i : {o.i, o.j})
            if (i >= fixed)
              for (int k = 0; k < width; k++)
                ks[used++] = (fitcam ? 4 : 0) + width * (i - fixed) + k;
        }
        if (!used)
          continue;
        for (int p = 1; p < used; ++p) {
          int key = ks[p], q = p;
          while (q && ks[q - 1] > key) {
            ks[q] = ks[q - 1];
            --q;
          }
          ks[q] = key;
        }
        auto r = eval.get(o, initial);
        double jac[4][12]{};
        eval.jacobian(o, ks, used, fixed, fitcam, jac, width);
        for (int d = 0; d < nd; d++) {
          double weight = 1 / sqrt(1 + pow(r[d] / .006, 2));
          for (int p = 0; p < used; p++) {
            const double coeff = weight * jac[d][p];
            if (coeff == 0)
              continue;
            b.at<double>(ks[p]) -= coeff * r[d];
            auto *row = A.ptr<double>(ks[p]);
            for (int q = 0; q <= p; q++)
              row[ks[q]] += coeff * jac[d][q];
          }
        }
      }
      if (cv::norm(b, cv::NORM_INF) < 1e-7)
        break;
      // The pose-first solver only consumes upper-triangle entries
      // belonging to the (at most four) camera rows.
      const int mirror = nativePortrait ? (fitcam ? 4 : 0) : size;
      for (int row = 0; row < size; ++row)
        for (int col = 0; col < std::min(row, mirror); ++col)
          A.at<double>(col, row) = A.at<double>(row, col);
      bool accepted = false;
      double improvement = 0;
      for (int trial = 0; trial < 10; trial++) {
        auto L = A.clone();
        for (int k = 0; k < size; k++)
          L.at<double>(k, k) += lambda * std::max(1e-6, A.at<double>(k, k));
        if (!(nativePortrait ? contactSolve(L, b, step, fitcam ? 4 : 0) : cv::solve(L, b, step, cv::DECOMP_CHOLESKY))) {
          lambda *= 10;
          continue;
        }
        State next = s;
        for (int k = 0; k < size; k++)
          parameter(next, k, fixed, fitcam, width) += step.at<double>(k);
        double now = valid(next) ? cost(next, obs, raw, initial, count) : 1e100;
        if (std::isfinite(now) && now < current) {
          improvement = current - now;
          current = now;
          s = next;
          lambda = std::max(1e-9, lambda * .3);
          accepted = true;
          break;
        }
        lambda *= 5;
      }
      if (!accepted || improvement < (nativePortrait ? (precision ? 1e-6 : 1e-5) : 1e-12))
        break;
    }
  }
  // Disconnected text groups can slide along a border with a deceptively low
  // local error. Seed only each NEW group's gauge from model-relative motion,
  // preserving the group's internal observations and every frozen anchor.
  void seed(State &s, const std::vector<Edge> &edges, const std::array<H, 32> &raw, int count,
            int fixed) {
    std::array<int, 32> p;
    std::iota(p.begin(), p.end(), 0);
    auto find = [&](int i) {
      while (p[i] != i)
        i = p[i];
      return i;
    };
    for (auto &e : edges)
      if (!e.line)
        p[find(e.i)] = find(e.j);
    for (int i = fixed; i < count; i++) {
      bool first = true;
      int g = find(i);
      for (int j = 0; j < i; j++)
        if (find(j) == g) {
          first = false;
          break;
        }
      if (!first)
        continue;
      const auto predicted = frameTransform(s, i - 1) * N * raw[i - 1].inv() * raw[i] * Ni;
      std::array<V, 5> source, target;
      for (unsigned k = 0; k < 5; ++k) {
        const auto v = proj(N, grid[k]);
        source[k] = proj(camera(s.c), v) * exp(s.m[i].scale);
        target[k] = proj(predicted, v);
      }
      const auto desired = rigid(source, target);
      const auto t = V(desired.x, desired.y);
      const double a = desired.a - s.m[i].a;
      auto shift = t - rot(a, V(s.m[i].x, s.m[i].y));
      for (int j = i; j < count; j++)
        if (find(j) == g) {
          auto v = rot(a, V(s.m[j].x, s.m[j].y)) + shift;
          s.m[j].a += a;
          s.m[j].x = v.x;
          s.m[j].y = v.y;
        }
    }
  }
  static double median(std::vector<double> v) {
    if (v.empty())
      return 0;
    std::nth_element(v.begin(), v.begin() + v.size() / 2, v.end());
    return v[v.size() / 2];
  }
  static double edgeError(const State &s, const Edge &e) {
    std::vector<double> errs;
    const auto from = frameTransform(s, e.i), to = frameTransform(s, e.j);
    const auto inverseTo = to.inv();
    for (unsigned k = 0; k < e.a.size(); k++) {
      auto a = proj(from, e.a[k]);
      auto pixel = proj(Ni, proj(inverseTo, a));
      if (!e.line)
        errs.push_back(cv::norm(pixel - proj(Ni, e.b[k])));
      else {
        V p = proj(Ni, e.b[0]), q = proj(Ni, e.b[1]), d = q - p;
        errs.push_back(std::abs((pixel - p).dot(V(-d.y, d.x))) / cv::norm(d));
      }
    }
    if (e.line) {
      Edge rev = e;
      std::swap(rev.i, rev.j);
      std::swap(rev.a, rev.b);
      const auto inverseFrom = from.inv();
      for (auto a : rev.a) {
        auto w = proj(to, a);
        auto pixel = proj(Ni, proj(inverseFrom, w));
        V p = proj(Ni, rev.b[0]), q = proj(Ni, rev.b[1]), d = q - p;
        errs.push_back(std::abs((pixel - p).dot(V(-d.y, d.x))) / cv::norm(d));
      }
    }
    return median(errs);
  }
  State fit(const std::array<H, 32> &raw, int count, std::vector<Edge> &edges) {
    State s{};
    int fixed = initialized ? 8 : 1;
    bool fitCamera = !initialized;
    if (initialized) {
      unsigned points = 0, observed = 0;
      std::array<bool, 32> frames{};
      for (const auto &edge : edges)
        if (!edge.line && edge.i >= fixed) {
          points += edge.a.size();
          frames[edge.i] = true;
        }
      for (bool present : frames)
        if (present)
          ++observed;
      // Parallel borders and model priors alone cannot establish a new paper
      // projection. Wait for distributed, bidirectionally verified point data.
      fitCamera = points >= 24 && observed >= 3;
    }
    if (!initialized) {
      H C = raw[0] * Ni;
      C *= 1 / C(2, 2);
      V center(C(0, 2), C(1, 2));
      for (int j = 0; j < 3; j++) {
        C(0, j) -= center.x * C(2, j);
        C(1, j) -= center.y * C(2, j);
      }
      double len = hypot(C(0, 0), C(1, 0));
      V u(C(0, 0) / len, C(1, 0) / len), v(-u.y, u.x);
      double diag = v.dot(V(C(0, 1), C(1, 1))), scale = sqrt(len * diag);
      if (!std::isfinite(scale))
        throw std::runtime_error("invalid model camera");
      initial = {C(2, 0), C(2, 1), .5 * log(len / diag), u.dot(V(C(0, 1), C(1, 1))) / scale};
      gauge = {scale * u.x, scale * v.x, center.x, scale * u.y, scale * v.y, center.y, 0, 0, 1};
      s.c = initial;
      std::array<V, 5> a, b;
      for (int i = 0; i < count; i++) {
        for (int k = 0; k < 5; k++) {
          a[k] = proj(camera(s.c) * N, grid[k]);
          b[k] = proj(gauge.inv() * raw[i], grid[k]);
        }
        s.m[i] = rigid(a, b);
      }
      s.m[0] = {};
    } else {
      s.c = initial;
      s.fixedGeometry = 8;
      s.anchors = frozenGeometry;
      for (int k = 0; k < 8; k++)
        s.m[k] = frozen[k];
      for (int i = 8; i < count; ++i) {
        const auto predicted = frameTransform(s, i - 1) * N * raw[i - 1].inv() * raw[i] * Ni;
        std::array<V, 5> a, b;
        s.m[i].scale = s.m[i - 1].scale;
        for (unsigned k = 0; k < 5; ++k) {
          const auto v = proj(N, grid[k]);
          a[k] = proj(camera(s.c), v) * exp(s.m[i].scale);
          b[k] = proj(predicted, v);
        }
        const auto motion = rigid(a, b);
        s.m[i].a = motion.a;
        s.m[i].x = motion.x;
        s.m[i].y = motion.y;
      }
    }
    seed(s, edges, raw, count, fixed);
    optimize(s, edges, raw, count, fixed, fitCamera);
    for (int round = 0; round < 2; round++) {
      const auto before = edges.size();
      edges.erase(std::remove_if(edges.begin(), edges.end(),
                                 [&](const Edge &e) { return edgeError(s, e) > 1.5; }),
                  edges.end());
      if (edges.size() == before)
        break;
      seed(s, edges, raw, count, fixed);
      optimize(s, edges, raw, count, fixed, fitCamera);
    }
    initial = s.c;
    if (count == 32)
      for (int k = 0; k < 8; k++) {
        frozen[k] = s.m[24 + k];
        frozenGeometry[k] = frameTransform(s, 24 + k);
      }
    initialized = true;
    return s;
  }
};
struct FeatureImage {
  cv::Mat gray, full, half;
  mutable cv::Mat fullSum, fullSquare, halfSum, halfSquare;
  void releaseNcc() const {
    fullSum.release();
    fullSquare.release();
    halfSum.release();
    halfSquare.release();
  }
  std::vector<cv::Point2f> corners;
  std::vector<std::array<V, 2>> lines;
};
FeatureImage features(const cv::Mat &gray, bool linesOnly = false) {
  FeatureImage f;
  cv::GaussianBlur(gray, f.gray, {3, 3}, 0);
  if (!linesOnly) {
    f.gray.convertTo(f.full, CV_32F);
    cv::resize(f.full, f.half, {40, gray.rows / 2}, 0, 0, cv::INTER_AREA);
    cv::goodFeaturesToTrack(f.full, f.corners, 48, .025, 4, cv::noArray(), 3);
    if (!f.corners.empty())
      cv::cornerSubPix(f.full, f.corners, {3, 3}, {-1, -1},
                       {cv::TermCriteria::COUNT | cv::TermCriteria::EPS, 12, .01});
    f.corners.erase(std::remove_if(f.corners.begin(), f.corners.end(),
                                   [&](cv::Point2f p) {
                                     return p.x < 8 || p.x > 71 || p.y < 8 || p.y > gray.rows - 9;
                                   }),
                    f.corners.end());
  }
  std::vector<cv::Vec4f> ls;
  cv::createLineSegmentDetector(cv::LSD_REFINE_STD)->detect(f.gray, ls);
  struct Line {
    double angle, rho, lo, hi, weight;
  };
  std::vector<Line> merged;
  for (auto l : ls) {
    V a(l[0], l[1]), b(l[2], l[3]), v = b - a;
    double len = cv::norm(v);
    if (len < (linesOnly ? 24 : 40))
      continue;
    V t = v / len;
    if (t.x < 0)
      t = -t;
    double theta = atan2(t.y, t.x);
    V n(-t.y, t.x), mid = (a + b) * .5;
    bool found = false;
    for (auto &k : merged) {
      if (std::abs(.5 * Solver::wrap(2 * (theta - k.angle))) > .055)
        continue;
      V kt(cos(k.angle), sin(k.angle)), kn(-kt.y, kt.x);
      double lo = std::min(a.dot(kt), b.dot(kt)), hi = std::max(a.dot(kt), b.dot(kt));
      if (std::abs(kn.dot(mid) - k.rho) > 2.8 ||
          std::min(hi, k.hi) - std::max(lo, k.lo) < .5 * std::min(len, k.hi - k.lo))
        continue;
      double w = k.weight + len;
      k.rho = (k.rho * k.weight + kn.dot(mid) * len) / w;
      k.weight = w;
      k.lo = std::min(k.lo, lo);
      k.hi = std::max(k.hi, hi);
      found = true;
      break;
    }
    if (!found)
      merged.push_back(
          {theta, n.dot(mid), std::min(a.dot(t), b.dot(t)), std::max(a.dot(t), b.dot(t)), len});
  }
  if (merged.size() > 64)
    throw std::runtime_error("metric_feature_complexity");
  for (auto l : merged) {
    V t(cos(l.angle), sin(l.angle)), n(-t.y, t.x);
    f.lines.push_back({t * l.lo + n * l.rho, t * l.hi + n * l.rho});
  }
  return f;
}
// Fixed 5/9-pixel patches avoid repeated generic correlation setup. Image
// sums are reused for close neighbours and retired after their last point edge.
// Double accumulators preserve low-contrast covariance; no fast-math is used.
template <int Side>
void patchNcc(const FeatureImage &f, bool half, cv::Rect roi, const cv::Mat &patch,
              cv::Mat &scores) {
  const auto &image = half ? f.half : f.full;
  auto &sum = half ? f.halfSum : f.fullSum;
  auto &square = half ? f.halfSquare : f.fullSquare;
  if (sum.empty())
    cv::integral(image, sum, square, CV_64F, CV_64F);
  double mean = 0, variance = 0;
  std::array<double, Side * Side> weights;
  for (int y = 0; y < Side; ++y)
    for (int x = 0; x < Side; ++x)
      mean += patch.at<float>(y, x);
  mean /= Side * Side;
  for (int y = 0; y < Side; ++y)
    for (int x = 0; x < Side; ++x) {
      double v = patch.at<float>(y, x) - mean;
      weights[y * Side + x] = v;
      variance += v * v;
    }
  scores.create(roi.height - Side + 1, roi.width - Side + 1, CV_32F);
  for (int y = 0; y < scores.rows; ++y) {
    auto dst = scores.ptr<float>(y);
    int py = roi.y + y;
    const auto s0 = sum.ptr<double>(py), s1 = sum.ptr<double>(py + Side),
               q0 = square.ptr<double>(py), q1 = square.ptr<double>(py + Side);
    for (int x = 0; x < scores.cols; ++x) {
      int px = roi.x + x;
      double targetSum = s1[px + Side] - s1[px] - s0[px + Side] + s0[px];
      double targetSquare = q1[px + Side] - q1[px] - q0[px + Side] + q0[px];
      double targetVariance = targetSquare - targetSum * targetSum / (Side * Side);
      if (targetVariance <= 1e-6 || variance <= 1e-6) {
        dst[x] = -2;
        continue;
      }
      double a = 0, b = 0, c = 0, d = 0;
      for (int row = 0; row < Side; ++row) {
        const auto src = image.ptr<float>(py + row) + px;
        const auto w = weights.data() + row * Side;
        int col = 0;
        for (; col + 3 < Side; col += 4) {
          a += src[col] * w[col];
          b += src[col + 1] * w[col + 1];
          c += src[col + 2] * w[col + 2];
          d += src[col + 3] * w[col + 3];
        }
        for (; col < Side; ++col)
          a += src[col] * w[col];
      }
      dst[x] =
          float(std::max(-1., std::min(1., ((a + b) + (c + d)) / sqrt(variance * targetVariance))));
    }
  }
}
bool track(const FeatureImage &i, const FeatureImage &j, V p, const H &T, V &out) {
  V pred = proj(T, p), ph = (p + V(.5, .5)) * .5 - V(.5, .5),
    qh = (pred + V(.5, .5)) * .5 - V(.5, .5);
  if (!std::isfinite(qh.x) || !std::isfinite(qh.y) || qh.x < -14 || qh.x > 54 || qh.y < -14 ||
      qh.y > j.half.rows + 14)
    return false;
  cv::Mat small, large;
  cv::getRectSubPix(i.half, {5, 5}, ph, small);
  cv::getRectSubPix(i.full, {9, 9}, p, large);
  int x0 = std::max(0, int(floor(qh.x)) - 14), y0 = std::max(0, int(floor(qh.y)) - 14),
      x1 = std::min(40, int(ceil(qh.x)) + 15), y1 = std::min(j.half.rows, int(ceil(qh.y)) + 15);
  if (x1 - x0 < 5 || y1 - y0 < 5)
    return false;
  cv::Mat scores;
  patchNcc<5>(j, true, cv::Rect(x0, y0, x1 - x0, y1 - y0), small, scores);
  std::vector<std::pair<double, V>> candidates;
  for (int attempt = 0; attempt < 4; attempt++) {
    double s;
    cv::Point at;
    cv::minMaxLoc(scores, nullptr, &s, nullptr, &at);
    if (s < .45)
      break;
    double cx = (at.x + x0 + 2) * 2 + .5, cy = (at.y + y0 + 2) * 2 + .5;
    for (int y = std::max(0, at.y - 2); y < std::min(scores.rows, at.y + 3); y++)
      for (int x = std::max(0, at.x - 2); x < std::min(scores.cols, at.x + 3); x++)
        scores.at<float>(y, x) = -2;
    int left = std::max(0, int(floor(cx)) - 7), top = std::max(0, int(floor(cy)) - 7),
        right = std::min(80, int(ceil(cx)) + 8), bottom = std::min(j.full.rows, int(ceil(cy)) + 8);
    if (right - left < 9 || bottom - top < 9)
      continue;
    cv::Mat fine;
    patchNcc<9>(j, false, cv::Rect(left, top, right - left, bottom - top), large, fine);
    double best;
    cv::minMaxLoc(fine, nullptr, &best, nullptr, &at);
    V offset;
    for (int axis = 0; axis < 2; axis++) {
      if (axis == 0 && (at.x <= 0 || at.x >= fine.cols - 1))
        continue;
      if (axis == 1 && (at.y <= 0 || at.y >= fine.rows - 1))
        continue;
      double v0 = fine.at<float>(at.y - (axis == 1), at.x - (axis == 0)), v1 = fine.at<float>(at),
             v2 = fine.at<float>(at.y + (axis == 1), at.x + (axis == 0));
      double den = v0 + v2 - 2 * v1, d = den < -1e-5 ? .5 * (v0 - v2) / den : 0;
      if (std::abs(d) < .75)
        (axis == 0 ? offset.x : offset.y) = d;
    }
    V q(left + at.x + 4 + offset.x, top + at.y + 4 + offset.y);
    if (q.x < 5 || q.x > 74 || q.y < 5 || q.y > j.full.rows - 6)
      continue;
    bool dup = false;
    for (auto c : candidates)
      dup |= cv::norm(c.second - q) < 2;
    if (!dup)
      candidates.push_back({best, q});
  }
  std::sort(candidates.begin(), candidates.end(),
            [](auto &a, auto &b) { return a.first > b.first; });
  if (candidates.empty() || candidates[0].first < .86 ||
      (candidates.size() > 1 && candidates[0].first - candidates[1].first < .035))
    return false;
  out = candidates[0].second;
  return true;
}
bool consensus(std::vector<V> &a, std::vector<V> &b) {
  if (a.size() < 6)
    return false;
  std::mt19937 rng(0x503332);
  std::vector<unsigned> best;
  int trials = 1000;
  for (int iteration = 0; iteration < trials; iteration++) {
    std::array<int, 4> ids;
    bool unique = true;
    for (int k = 0; k < 4; k++) {
      ids[k] = rng() % a.size();
      for (int j = 0; j < k; j++)
        if (ids[k] == ids[j])
          unique = false;
    }
    if (!unique)
      continue;
    cv::Point2f x[4], y[4];
    for (int k = 0; k < 4; k++) {
      x[k] = a[ids[k]];
      y[k] = b[ids[k]];
    }
    cv::Mat h = cv::getPerspectiveTransform(x, y);
    H T;
    memcpy(T.val, h.ptr<double>(), sizeof(T.val));
    std::vector<unsigned> in;
    for (unsigned k = 0; k < a.size(); k++)
      if (cv::norm(proj(T, a[k]) - b[k]) <= 1.2)
        in.push_back(k);
    if (in.size() > best.size()) {
      best = std::move(in);
      const double ratio = double(best.size()) / a.size(), miss = 1 - ratio * ratio * ratio * ratio;
      if (miss > 0 && miss < 1)
        trials = std::min(trials, std::max(32, int(std::ceil(std::log(1e-5) / std::log(miss)))));
      if (best.size() == a.size())
        break;
    }
  }
  if (best.size() < 6)
    return false;
  cv::Mat A(best.size() * 2, 8, CV_64F), rhs(best.size() * 2, 1, CV_64F), sol;
  for (unsigned r = 0; r < best.size(); r++) {
    auto x = a[best[r]], y = b[best[r]];
    double row0[8] = {x.x, x.y, 1, 0, 0, 0, -x.x * y.x, -x.y * y.x},
           row1[8] = {0, 0, 0, x.x, x.y, 1, -x.x * y.y, -x.y * y.y};
    memcpy(A.ptr<double>(2 * r), row0, sizeof(row0));
    memcpy(A.ptr<double>(2 * r + 1), row1, sizeof(row1));
    rhs.at<double>(2 * r) = y.x;
    rhs.at<double>(2 * r + 1) = y.y;
  }
  if (!cv::solve(A, rhs, sol, cv::DECOMP_SVD))
    return false;
  H T;
  for (int k = 0; k < 8; k++)
    T.val[k] = sol.at<double>(k);
  T(2, 2) = 1;
  std::vector<V> aa, bb;
  for (unsigned k = 0; k < a.size(); k++)
    if (cv::norm(proj(T, a[k]) - b[k]) <= 1.2) {
      aa.push_back(a[k]);
      bb.push_back(b[k]);
    }
  a = aa;
  b = bb;
  if (a.size() < 6)
    return false;
  double xlo = 1e9, xhi = -1e9, ylo = 1e9, yhi = -1e9;
  for (auto p : a) {
    xlo = std::min(xlo, p.x);
    xhi = std::max(xhi, p.x);
    ylo = std::min(ylo, p.y);
    yhi = std::max(yhi, p.y);
  }
  return xhi - xlo >= 12 && yhi - ylo >= 35;
}
std::vector<Edge> matchFeatures(const std::vector<FeatureImage> &f, const std::array<H, 32> &raw,
                                const std::vector<BinaryFeatures> &binary) {
  std::vector<Edge> out;
  for (unsigned i = 1; i < f.size(); i++) {
    for (int distance : {1, 2, 4, 8}) {
      int j = int(i) - distance;
      if (j < 0)
        continue;
      H t = raw[j].inv() * raw[i];
      Edge e;
      e.i = i;
      e.j = j;
      bool reliable = false;
      if (distance <= 2 && !binary.empty()) {
        const auto forward = mutualBinaryMatches(binary[i], binary[j]);
        for (unsigned k = 0; k < forward.size(); ++k)
          if (forward[k] >= 0) {
            e.a.emplace_back(binary[i].points[k]);
            e.b.emplace_back(binary[j].points[forward[k]]);
          }
        reliable = consensus(e.a, e.b);
        if (!reliable) {
          e.a.clear();
          e.b.clear();
        }
      }
      // Full-paper descriptors resolve scale/rotation and weak border texture;
      // retain the existing point tracker only when no such edge is verified.
      if (!reliable && distance <= 2 && f[i].corners.size() >= 6) {
        std::vector<V> forwardA, forwardB;
        for (auto p : f[i].corners) {
          V q;
          if (track(f[i], f[j], p, t, q)) {
            forwardA.emplace_back(p);
            forwardB.push_back(q);
          }
        }
        if (forwardA.size() >= 6) {
          const auto inverse = t.inv();
          for (unsigned k = 0; k < forwardA.size(); ++k) {
            V r;
            if (track(f[j], f[i], forwardB[k], inverse, r) && cv::norm(r - forwardA[k]) <= .85) {
              e.a.push_back(forwardA[k]);
              e.b.push_back(forwardB[k]);
            }
          }
        }
      }
      if (reliable || consensus(e.a, e.b)) {
        for (auto &p : e.a)
          p = proj(N, p);
        for (auto &p : e.b)
          p = proj(N, p);
        out.push_back(e);
      }
      auto &a = f[i].lines;
      auto &b = f[j].lines;
      std::vector<double> costs(a.size() * b.size(), 1e9);
      for (unsigned ia = 0; ia < a.size(); ia++) {
        auto p = proj(t, a[ia][0]), q = proj(t, a[ia][1]), va = q - p;
        double th = atan2(va.y, va.x);
        for (unsigned ib = 0; ib < b.size(); ib++) {
          auto v = b[ib][1] - b[ib][0];
          double len = cv::norm(v);
          V dir = v / len, n(-dir.y, dir.x);
          double angle = std::abs(.5 * Solver::wrap(2 * (th - atan2(dir.y, dir.x))));
          double perp = sqrt((pow((p - b[ib][0]).dot(n), 2) + pow((q - b[ib][0]).dot(n), 2)) * .5);
          double pa = p.dot(dir), qa = q.dot(dir), ba = b[ib][0].dot(dir), bb = b[ib][1].dot(dir),
                 over = std::min(std::max(pa, qa), std::max(ba, bb)) -
                        std::max(std::min(pa, qa), std::min(ba, bb));
          if (angle <= .23 && perp <= 7 && over >= 10)
            costs[ia * b.size() + ib] = pow(perp / 3, 2) + pow(angle / .1, 2);
        }
      }
      for (unsigned ia = 0; ia < a.size() && !b.empty(); ia++) {
        auto begin = costs.begin() + ia * b.size();
        unsigned ib = std::min_element(begin, begin + b.size()) - begin;
        double cost = costs[ia * b.size() + ib];
        if (cost > 8)
          continue;
        bool good = true;
        for (unsigned k = 0; k < a.size(); k++)
          if (k != ia && costs[k * b.size() + ib] - cost < .4)
            good = false;
        for (unsigned k = 0; k < b.size(); k++)
          if (k != ib && costs[ia * b.size() + k] - cost < .4)
            good = false;
        if (good) {
          Edge e;
          e.i = i;
          e.j = j;
          e.line = true;
          for (int k = 0; k < 2; k++) {
            e.a.push_back(proj(N, a[ia][k]));
            e.b.push_back(proj(N, b[ib][k]));
          }
          out.push_back(e);
        }
      }
    }
    if (i >= 2)
      f[i - 2].releaseNcc();
  }
  for (const auto &image : f)
    image.releaseNcc();
  return out;
}

float finePixel(const cv::Mat &image, V p) {
  const int x = int(p.x), y = int(p.y);
  const double a = p.x - x, b = p.y - y;
  const auto row = image.ptr<std::uint8_t>(y), next = image.ptr<std::uint8_t>(y + 1);
  return float((row[x] * (1 - a) + row[x + 1] * a) * (1 - b) +
               (next[x] * (1 - a) + next[x + 1] * a) * b);
}
bool insideFine(const cv::Mat &image, V p, double margin = 1) {
  return std::isfinite(p.x) && std::isfinite(p.y) && p.x >= margin && p.y >= margin &&
         p.x < image.cols - margin - 1 && p.y < image.rows - margin - 1;
}
// Inverse-compositional, contrast-normalized subpixel registration. The patch
// is warped by the current paper geometry before fitting a small translation;
// it never shears a frame to improve a local score. Lines fit only their normal.
bool fineShift(const cv::Mat &source, const cv::Mat &target, const H &map, const H &inverse, V sourcePoint, V &shift,
               V normal = V()) {
  constexpr int Side = 11, Count = Side * Side;
  std::array<double, Count> value, gx, gy;
  const V center = proj(map, sourcePoint);
  double sum = 0, square = 0, sx = 0, sy = 0;
  if (cv::norm(shift) > 4)
    return false;
  unsigned at = 0;
  // Neighbouring gradient stencils share most source samples. The four outer
  // corners are not part of any stencil and must not add a new border rejection.
  std::array<float, (Side + 2) * (Side + 2)> sampled;
  for (int y = -6; y <= 6; ++y)
    for (int x = -6; x <= 6; ++x) {
      if (std::abs(x) == 6 && std::abs(y) == 6)
        continue;
      const auto q = proj(inverse, center + V(x, y));
      if (!insideFine(source, q))
        return false;
      sampled[(y + 6) * (Side + 2) + x + 6] = finePixel(source, q);
    }
  for (int y = -5; y <= 5; ++y)
    for (int x = -5; x <= 5; ++x) {
      const int k = (y + 6) * (Side + 2) + x + 6;
      value[at] = sampled[k];
      gx[at] = (sampled[k + 1] - sampled[k - 1]) * .5;
      gy[at] = (sampled[k + Side + 2] - sampled[k - Side - 2]) * .5;
      sum += value[at];
      square += value[at] * value[at];
      sx += gx[at];
      sy += gy[at];
      ++at;
    }
  const double mean = sum / Count, stdev = sqrt(std::max(0., square / Count - mean * mean));
  if (stdev < 8)
    return false;
  // One common normalization per patch. A divide for each pixel is
  // particularly expensive on ARMv7. Keep the fit in double precision.
  const double scale = 1. / stdev, mx = sx / Count, my = sy / Count;
  double xx = 0, xy = 0, yy = 0;
  for (int k = 0; k < Count; ++k) {
    value[k] = (value[k] - mean) * scale;
    gx[k] = (gx[k] - mx) * scale;
    gy[k] = (gy[k] - my) * scale;
    xx += gx[k] * gx[k];
    xy += gx[k] * gy[k];
    yy += gy[k] * gy[k];
  }
  const bool line = cv::norm(normal) > .5;
  double determinant = xx * yy - xy * xy,
         lineH = normal.x * normal.x * xx + 2 * normal.x * normal.y * xy + normal.y * normal.y * yy;
  if (line ? (lineH < .02) : (determinant < .08 * (xx + yy) * (xx + yy)))
    return false;
  V best = shift;
  double bestScore = -2;
  for (int iteration = 0; iteration < 9; ++iteration) {
    std::array<double, Count> moving;
    double sj = 0, jj = 0;
    at = 0;
    // Every sample has the same fractional offset. Check the stencil
    // once and reuse the four bilinear weights for the whole iteration.
    const V corner = center + shift - V(5, 5);
    if (!insideFine(target, corner) || !insideFine(target, corner + V(10, 10)))
      return false;
    const int ix = int(corner.x), iy = int(corner.y);
    const double a = corner.x - ix, b = corner.y - iy;
    std::array<double, Side> prior;
    const auto *first = target.ptr<uint8_t>(iy) + ix;
    for (int x = 0; x < Side; ++x)
      prior[x] = first[x] * (1 - a) + first[x + 1] * a;
    for (int y = 0; y < Side; ++y) {
      const auto *bottom = target.ptr<uint8_t>(iy + y + 1) + ix;
      for (int x = 0; x < Side; ++x) {
        const double next = bottom[x] * (1 - a) + bottom[x + 1] * a;
        moving[at] = float(prior[x] * (1 - b) + next * b);
        prior[x] = next;
        sj += moving[at];
        jj += moving[at] * moving[at];
        ++at;
      }
    }
    const double mj = sj / Count, sd = sqrt(std::max(0., jj / Count - mj * mj));
    if (sd < 8)
      return false;
    const double targetScale = 1. / sd;
    double bx = 0, by = 0, score = 0;
    for (int k = 0; k < Count; ++k) {
      double normalized = (moving[k] - mj) * targetScale, diff = normalized - value[k];
      bx += gx[k] * diff;
      by += gy[k] * diff;
      score += normalized * value[k];
    }
    score /= Count;
    if (score > bestScore) {
      bestScore = score;
      best = shift;
    }
    V step = line ? normal * (-(bx * normal.x + by * normal.y) / lineH)
                  : V((xy * by - yy * bx) / determinant, (xy * bx - xx * by) / determinant);
    if (!std::isfinite(step.x) || !std::isfinite(step.y) || cv::norm(step) > 2)
      break;
    shift += step;
    if (cv::norm(shift) > 4)
      break;
    if (cv::norm(step) < .01)
      break;
  }
  shift = best;
  return bestScore >= .94;
}
std::vector<cv::Mat> precisionImages(const std::vector<FramePtr> &frames) {
  std::vector<cv::Mat> out;
  out.reserve(frames.size());
  for (const auto &f : frames) {
    if (f->width < 2 || f->height < 2 || f->storage.size() < std::size_t(f->width) * f->height)
      return {};
    cv::Mat raw = f->raw(), small;
    if (f->fullField())
      small = f->detail();
    else if (f->rotation == Rotation::CounterClockwise90) {
      // The observation and the refined patches must share upright coordinates.
      // Reduce before rotating, so this never duplicates a sensor plane.
      cv::Mat reduced;
      resizeCamera(raw, reduced, 288, 160);
      cv::rotate(reduced, small, cv::ROTATE_90_COUNTERCLOCKWISE);
      if (f->darkPaper.enabled())
        f->darkPaper.apply(small.data, small.data, small.total());
    } else if (f->darkPaper.enabled()) {
      auto lut = f->darkPaper.lookupTable();
      resizeCameraTone(raw, small, 160, 288, lut.data());
    } else
      resizeCamera(raw, small, 160, 288);
    if (f->rotation == Rotation::None && !f->fullField())
      contactBlur(small, small);
    else
      cv::GaussianBlur(small, small, {3, 3}, 0);
    out.push_back(small);
  }
  return out;
}
struct ScratchAdmission {
  std::shared_ptr<Budget> budget;
  std::size_t bytes;
  ScratchAdmission(std::shared_ptr<Budget> b, std::size_t n) : budget(std::move(b)), bytes(n) {
    std::lock_guard<std::recursive_mutex> lock(budget->admission);
    budget->require(bytes);
    if (budget->limits.allocationProbe && !budget->limits.allocationProbe(bytes))
      throw MemoryError("memory_allocation_failed");
    budget->other += bytes;
  }
  ~ScratchAdmission() {
    std::lock_guard<std::recursive_mutex> lock(budget->admission);
    budget->other -= bytes;
  }
};

BinaryFeatures frameDescriptors(const FramePtr &frame) {
  if (!frame->paperFeaturesReady) {
    cv::Mat raw = frame->raw(), image;
    const double scale = std::min(1., std::min(180. / raw.cols, 324. / raw.rows));
    const int width = std::max(2, int(raw.cols * scale)),
              height = std::max(2, int(raw.rows * scale));
    if (frame->fullField())
      image = frame->detail();
    else if (frame->darkPaper.enabled()) {
      auto lookup = frame->darkPaper.lookupTable();
      if (width == raw.cols && height == raw.rows)
        cv::LUT(raw, cv::Mat(1, 256, CV_8UC1, lookup.data()), image);
      else
        resizeCameraTone(raw, image, width, height, lookup.data());
    } else if (width == raw.cols && height == raw.rows)
      image = raw;
    else
      resizeCamera(raw, image, width, height);
    auto binary = paperFeatures(image);
    const H toModel = rawToWork(image.cols, image.rows, Rotation::None, 80, frame->thumbnailHeight());
    for (auto &point : binary.points)
      point = proj(toModel, point);
    const auto count = binary.points.size();
    if (count) {
      frame->paperFeatures.allocate(count * (sizeof(cv::Point2f) + 61), frame->budget,
                                    frame->budget->other);
      std::memcpy(frame->paperFeatures.bytes(), binary.points.data(), count * sizeof(cv::Point2f));
      for (unsigned i = 0; i < count; ++i)
        std::memcpy(frame->paperFeatures.bytes() + count * sizeof(cv::Point2f) + i * 61,
                    binary.descriptors.ptr<uint8_t>(i), 61);
    }
    frame->paperFeatureCount = count;
    frame->paperFeaturesReady = true;
  }
  BinaryFeatures result;
  const auto count = frame->paperFeatureCount;
  if (count) {
    result.points.resize(count);
    std::memcpy(result.points.data(), frame->paperFeatures.bytes(), count * sizeof(cv::Point2f));
    result.descriptors =
        cv::Mat(count, 61, CV_8UC1, frame->paperFeatures.bytes() + count * sizeof(cv::Point2f));
  }
  return result;
}
std::vector<BinaryFeatures> descriptorImages(const std::vector<FramePtr> &frames,
                                             const std::atomic<bool> *cancelled = nullptr) {
  for (const auto &frame : frames)
    if (frame->width < 2 || frame->height < 2 ||
        frame->storage.size() < std::size_t(frame->width) * frame->height)
      return {};
  std::vector<BinaryFeatures> out(frames.size());
  std::atomic<unsigned> next{0};
  std::atomic<bool> stopped{false};
  std::exception_ptr failures[2];
  const auto run = [&](unsigned worker) noexcept {
    try {
      while (!stopped && (!cancelled || !*cancelled)) {
        const auto i = next.fetch_add(1);
        if (i >= frames.size())
          break;
        out[i] = frameDescriptors(frames[i]);
      }
    } catch (...) {
      failures[worker] = std::current_exception();
      stopped = true;
    }
  };
  // Only the render owner calls this routine. Each frame is claimed once;
  // compact descriptors live on that existing frame owner, including its eight
  // overlap owners. No extra image history or full-resolution copy is retained.
  std::thread second(run, 1);
  run(0);
  second.join();
  for (auto &failure : failures)
    if (failure)
      std::rethrow_exception(failure);
  return out;
}
unsigned refinePrecision(std::vector<Edge> &edges, const std::vector<cv::Mat> &fine, const State &state,
                         const std::array<H, 32> &axes, const std::vector<FramePtr> *originals, bool nativePortrait) {
  H shrink = H::eye();
  if (originals) {
    const auto &first = originals->front();
    shrink = rawToWork(first->width, first->height, Rotation::None, 160, 120);
  }
  const H expand = shrink.inv();
  if (fine.empty())
    return 0;
  std::array<H, 32> local, toFine, fromFine;
  for (unsigned i = 0; i < fine.size(); ++i) {
    local[i] = frameTransform(state, i) * axes[i];
    toFine[i] = up * axes[i].inv();
    fromFine[i] = axes[i] * down;
  }
  unsigned refined = 0;
  for (auto &e : edges) {
    // Both ends already have final coordinates, with no free variables.
    if ((originals || nativePortrait) && unsigned(e.i) < state.fixedGeometry && unsigned(e.j) < state.fixedGeometry)
      continue;
    const H map = up * local[e.j].inv() * local[e.i] * down;
    const H sensorMap = originals ? expand * map * shrink : H::eye();
    const H inverse = map.inv(), sensorInverse = originals ? sensorMap.inv() : H::eye();
    if (!e.line) {
      // Preserve every coarse point and both link distances. On a
      // densely matched contact pair, spend more fine patches on the
      // immediate neighbour. Sparse pairs keep the original budget.
      const unsigned limit = nativePortrait && e.a.size() >= 16 ? (e.i - e.j == 2 ? 3 : 5) : 8;
      const unsigned stride = nativePortrait && e.a.size() > limit ? (e.a.size() + limit - 1) / limit : 1;
      for (unsigned k = 0; k < e.a.size(); k += stride) {
        const V p = proj(toFine[e.i], e.a[k]), q = proj(toFine[e.j], e.b[k]);
        V shift = q - proj(map, p);
        if (fineShift(fine[e.i], fine[e.j], map, inverse, p, shift)) {
          V located = proj(map, p) + shift;
          // Verify at sensor resolution only around observed corners. The
          // original pages stay immutable, no full-frame warp or copy.
          if (originals) {
            const V source = proj(expand, p);
            const V anchor = proj(sensorMap, source);
            V residual = proj(expand, located) - anchor;
            if (fineShift((*originals)[e.i]->raw(), (*originals)[e.j]->raw(), sensorMap, sensorInverse, source,
                          residual))
              located = proj(shrink, anchor + residual);
          }
          e.b[k] = proj(fromFine[e.j], located);
          ++refined;
        }
      }
    } else if (e.i - e.j <= 2) {
      const V a = proj(toFine[e.i], e.a[0]), b = proj(toFine[e.i], e.a[1]),
              q0 = proj(map, a), q1 = proj(map, b), direction = q1 - q0;
      const double length = cv::norm(direction);
      if (length < 1)
        continue;
      V n(-direction.y / length, direction.x / length);
      const V old0 = proj(toFine[e.j], e.b[0]), old1 = proj(toFine[e.j], e.b[1]),
              oldDirection = old1 - old0;
      const double oldLength = cv::norm(oldDirection);
      if (oldLength < 1)
        continue;
      V oldNormal(-oldDirection.y / oldLength, oldDirection.x / oldLength);
      double sx = 0, sy = 0, sxx = 0, sxy = 0;
      unsigned used = 0;
      for (double f : {.2, .5, .8}) {
        V p = a + (b - a) * f, q = proj(map, p);
        double denom = n.dot(oldNormal);
        if (std::abs(denom) < .8)
          continue;
        V shift = n * ((old0 - q).dot(oldNormal) / denom);
        if (fineShift(fine[e.i], fine[e.j], map, inverse, p, shift, n)) {
          double x = f - .5, y = shift.dot(n);
          sx += x;
          sy += y;
          sxx += x * x;
          sxy += x * y;
          ++used;
        }
      }
      if (used >= 2 && used * sxx - sx * sx > 1e-6) {
        double slope = (used * sxy - sx * sy) / (used * sxx - sx * sx),
               intercept = (sy - slope * sx) / used;
        if (std::abs(intercept) + .5 * std::abs(slope) > 4)
          continue;
        e.b[0] = proj(fromFine[e.j], q0 + n * (intercept - .5 * slope));
        e.b[1] = proj(fromFine[e.j], q1 + n * (intercept + .5 * slope));
        ++refined;
      }
    }
  }
  return refined;
}

} // namespace
namespace {
// Locate a printed rule in the full contact thumbnail. A valley has to
// cross both halves at the same slope. Isolated numeral strokes, lamp
// gradients and the silhouette of the scan are not orientation evidence.
bool contactRule(const cv::Mat &field, V &a, V &b) {
  constexpr int samples = 13;
  auto strength = [&](int x, int y) {
    const auto *p = field.ptr<uint8_t>(y) + x;
    const int stride = int(field.step);
    return std::min(int(p[-3 * stride]), int(p[3 * stride])) - p[0];
  };
  double best = 0;
  for (int y = 6; y < field.rows - 6; ++y) {
    const int seed = strength(40, y);
    if (seed < 9 || seed <= strength(40, y - 1) || seed < strength(40, y + 1))
      continue;
    for (int rise = -12; rise <= 12; ++rise) {
      double s = 0, sx = 0, sy = 0, xx = 0, xy = 0, yy = 0;
      for (int i = -6; i <= 6; ++i) {
        const int x = 40 + i * 5, r = y + int(std::lround(rise * i / 6.));
        if (r < 5 || r >= field.rows - 5)
          continue;
        double weight = 0, pos = 0;
        for (int d = -2; d <= 2; ++d) {
          const int w = std::max(0, strength(x, r + d) - 5);
          weight += w;
          pos += w * d;
        }
        if (weight < 6)
          continue;
        const double v = r + pos / weight;
        s += 1;
        sx += x;
        sy += v;
        xx += x * x;
        xy += x * v;
        yy += v * v;
      }
      if (s < samples - 1)
        continue;
      const double slope = (s * xy - sx * sy) / (s * xx - sx * sx);
      const double base = (sy - sx * slope) / s;
      const double error = (yy - sy * base - xy * slope) / s;
      if (error < .15 && s - error > best) {
        best = s - error;
        a = {10, base + slope * 10};
        b = {70, base + slope * 70};
      }
    }
  }
  return best > 0;
}

// Find recurring lower stroke edges on the already registered sheet. A
// sloping hand trajectory need not coincide with a printed line. Each
// sampled column contributes only sharp, locally horizontal transitions.
struct Baseline {
  struct Sample {
    V local, sheet;
    int frame;
  };
  std::vector<Sample> samples;
  std::array<float, 384> bins{};
  static constexpr double centre = 192;
  double slope = 0;
  static constexpr size_t maxSamples = 2048;
  bool collect(const State &state, const std::vector<cv::Mat> &fine, const std::array<H, 32> &axes,
               const H &gauge, double heading, bool first, bool upright,
               std::vector<Obs> &constraints, bool residual = false) {
    const V start = proj(gauge, world(state, 0, V()));
    const V along(std::cos(heading), std::sin(heading));
    const V normal(-along.y, along.x);
    samples.reserve(maxSamples);
    for (unsigned i = 0; i < fine.size(); i += 3) {
      const cv::Mat &src = fine[i];
      const H map = gauge * frameTransform(state, i);
      // Spread the bounded sample budget over the taller portrait field.
      for (int x = 22; x < 144; x += upright ? 5 : 3) {
        for (int y = 16; y < src.rows - 19; y++) {
          const auto *p = src.ptr<uchar>(y) + x;
          const int w = int(src.step[0]);
          const int g = p[2 * w] - p[-2 * w];
          if (g < 48 || std::abs(p[-2] - p[2]) > g * .85)
            continue;
          int a = p[w] - p[-3 * w], b = p[3 * w] - p[-w];
          if (a > g || b >= g)
            continue;
          V pt = proj(axes[i] * down, V(x, y + .5 * (b - a) / (2 * g - a - b)));
          const V q = (proj(map, pt) - start) * 2;
          samples.push_back({pt, {along.dot(q), normal.dot(q)}, int(i)});
          if (samples.size() >= maxSamples)
            return false;
          y += 3;
        }
      }
    }
    if (samples.size() < 75)
      return false;
    // One bin per fine-image row with linear votes. Bound work by
    // sampling every third view and at most five distinct printed rows.
    auto vote = [&](double m) {
      bins.fill(0);
      for (auto &s : samples) {
        double y = centre + s.sheet.y - m * s.sheet.x;
        if (!(y >= 0 && y < bins.size() - 1))
          continue;
        int k = int(y);
        bins[k] += 1 - (y - k);
        bins[k + 1] += y - k;
      }
      double total = 0;
      for (unsigned i = 1; i + 1 < bins.size(); i++)
        total += bins[i] * (bins[i - 1] + bins[i] + bins[i + 1]);
      return total;
    };
    double best = 0;
    // The initial direction comes from hand travel and can differ from
    // the printed line by up to about 20 degrees. After the first solve
    // search only for small residuals relative to the frozen overlap.
    const int range = residual ? 32 : first ? 120 : 24;
    for (int j = -range; j <= range; j++) {
      double value = vote(j * .004);
      if (value > best) {
        best = value;
        slope = j * .004;
      }
    }
    if (std::abs(slope) >= range * .004)
      return false;
    vote(slope);
    unsigned lines = 0;
    double dx2 = 0, dxy = 0;
    for (int iter = 0; iter < 5; iter++) {
      int pos = std::max_element(bins.begin(), bins.end()) - bins.begin();
      if (bins[pos] < 10)
        break;
      for (int k = std::max(0, pos - 7); k <= std::min(int(bins.size()) - 1, pos + 7); k++)
        bins[k] = 0;
      double n = 0, x = 0, y = 0, xx = 0, xy = 0;
      const Sample *left = nullptr, *right = nullptr;
      for (const auto &s : samples) {
        V p = s.sheet;
        if (std::abs(p.y - p.x * slope + centre - pos) > 1.5)
          continue;
        if (!left || p.x < left->sheet.x)
          left = &s;
        if (!right || p.x > right->sheet.x)
          right = &s;
        ++n;
        x += p.x;
        y += p.y;
        xx += p.x * p.x;
        xy += p.x * p.y;
      }
      if (n < 20 || right->sheet.x - left->sheet.x < 168 || right->frame - left->frame < 9)
        continue;
      double variance = xx - x * x / n, cov = xy - x * y / n;
      if (variance < 1200 * n || std::abs(cov / variance - slope) > .008)
        continue;
      ++lines;
      dx2 += variance;
      dxy += cov;
      if (!first && right->frame >= 8) {
        const int split = left->frame < 8 ? 8 : (left->frame + right->frame + 1) / 2;
        // Pick observed edges close to the common fit, not the furthest
        // outlier inside the histogram peak. Prefer the immutable
        // overlap, but allow a newly observed long row to level itself.
        const double m = cov / variance, c = (y - m * x) / n;
        left = right = nullptr;
        for (auto &s : samples) {
          const V p = s.sheet;
          if (std::abs(p.y - p.x * m - c) > .24)
            continue;
          if (s.frame < split && (!left || p.x < left->sheet.x))
            left = &s;
          if (s.frame >= split && (!right || p.x > right->sheet.x))
            right = &s;
        }
        if (!left || !right || right->sheet.x - left->sheet.x < 140)
          continue;
        Obs o{};
        o.type = 7;
        o.i = right->frame;
        o.j = left->frame;
        o.a[0] = left->local;
        o.a[1] = right->local;
        const V axis(gauge(1, 0), gauge(1, 1));
        o.b[0] = axis * ((upright ? 1. : .45) / cv::norm(axis));
        constraints.push_back(o);
      }
    }
    if (lines < 2)
      return false;
    slope = dxy / dx2;
    return true;
  }
};

// A tilted camera changes apparent scale as the print traverses its
// field. Estimate that trend per unit of forward travel. A single jump
// (e.g. a fold) is not evidence for a shared projection.
struct PerspectiveTrend {
  V median{};
  bool active = false;
  bool explains(V scale, double travel) const {
    if (!active || !(travel > 1.))
      return false;
    const V expected = median * travel;
    return cv::norm(V(std::log(scale.x), std::log(scale.y)) - expected) <
           std::max(.016, .55 * cv::norm(expected));
  }
  void measure(const std::vector<FramePtr> &frames, double aspect) {
    std::vector<double> along, across;
    for (unsigned i = 1; i < frames.size(); ++i) {
      const auto &links = frames[i]->links;
      if (!links || links->estimated || links->ambiguous || links->adjacent.translation ||
          links->adjacent.count < 10)
        continue;
      const auto &m = links->adjacent.local;
      const double travel = proj(m, {40, 72}).x - 40;
      if (!(travel > 1.))
        continue;
      const double a = std::hypot(m(0, 0), aspect * m(1, 0));
      if (!(a > .8 && a < 1.2))
        continue;
      const double b = (m(0, 0) * m(1, 1) - m(1, 0) * m(0, 1)) / a;
      if (!(b > .8 && b < 1.2))
        continue;
      along.push_back(std::log(a) / travel);
      across.push_back(std::log(b) / travel);
    }
    if (along.size() < 4)
      return;
    median = V(Solver::median(along), Solver::median(across));
    const double magnitude = cv::norm(median);
    if (magnitude < .001)
      return;
    unsigned agree = 0;
    for (unsigned i = 0; i < along.size(); ++i)
      agree += cv::norm(V(along[i], across[i]) - median) < .65 * magnitude;
    active = agree >= 4 && agree * 3 >= 2 * along.size();
  }
};

} // namespace
struct MetricMotion::Impl {
  Solver solver;
  std::array<V, 8> magnification{};
  std::array<Pose, 8> tail;
  unsigned tailCount = 0;
  bool textAxis = false;
  // Presentation only. The optical fit and its frozen camera coordinates
  // stay independent of the measured printed baseline.
  H level = H::eye();
  bool bypass = false;
  std::uint64_t next = 0;
  Timing timing;
};
MetricMotion::MetricMotion() = default;
MetricMotion::~MetricMotion() = default;
MetricMotion::Timing MetricMotion::timing() const { return impl_ ? impl_->timing : Timing{}; }
bool MetricMotion::active() const { return impl_ && impl_->solver.initialized && !impl_->bypass; }
std::vector<Pose> MetricMotion::tail() const {
  if (!impl_)
    return {};
  return {impl_->tail.begin(), impl_->tail.begin() + impl_->tailCount};
}
MetricMotion::Preparation MetricMotion::prepare(const std::vector<FramePtr> &frames,
                                                const std::shared_ptr<Budget> &budget,
                                                const std::atomic<bool> *cancelled) {
  if (!budget || frames.size() > 32)
    throw std::invalid_argument("paper_preparation_contract");
  const auto started = std::chrono::steady_clock::now();
  unsigned missing = 0;
  for (const auto &frame : frames) {
    if (!frame || frame->width < 2 || frame->height < 2 ||
        frame->storage.size() < size_t(frame->width) * frame->height)
      return {};
    missing += !frame->paperFeaturesReady;
  }
  if (!missing || (cancelled && *cancelled))
    return {};
  ScratchAdmission admission(budget, 24 * MiB);
  descriptorImages(frames, cancelled);
  unsigned remaining = 0;
  for (const auto &frame : frames)
    remaining += !frame->paperFeaturesReady;
  return {std::uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(
                            std::chrono::steady_clock::now() - started)
                            .count()),
          missing - remaining};
}
std::vector<Pose> MetricMotion::fit(const std::vector<Pose> &input,
                                    const std::vector<FramePtr> &frames,
                                    const std::shared_ptr<Budget> &budget, Source source,
                                    bool uprightPaper, bool restart) {
  const bool image = source == Source::Image;
  const bool hybrid = source != Source::Legacy;
  if (input.size() != frames.size() || input.size() < 2 || input.size() > 32)
    throw std::runtime_error("metric_window_range_mismatch");
  if (!budget)
    throw std::runtime_error("metric_budget_missing");
  if (!impl_) {
    impl_ = std::make_unique<Impl>();
    if (restart && image)
      impl_->next = input.front().index;
  }
  const bool continued = impl_->tailCount != 0;
  if (input.front().index != impl_->next)
    throw std::runtime_error("metric_window_sequence_mismatch");
  for (unsigned k = 0; k < input.size(); ++k)
    if (input[k].index != input.front().index + k)
      throw std::runtime_error("metric_window_sequence_mismatch");
  const bool upright = image && frames.front() &&
      PaperSpace(frames.front()->fullField(), frames.front()->rotation, uprightPaper).upright;
  // Account conservatively for OpenCV scratch, bounded point/line graphs and
  // the dense <=128-variable normal equations before any window allocation.
  // This is admission, not a new RSS cap; system memory remains authoritative.
  ScratchAdmission admission(
      budget,
      (image && frames.front() && (frames.front()->fullField() || upright)
           ? Baseline::maxSamples * sizeof(Baseline::Sample)
           : 0) +
          frames.size() * (80 * 144 * 6 + 4 * 112 * (sizeof(Obs) + sizeof(Edge) + 4 * sizeof(V))) +
          80 * 144 * 96 + 3 * 128 * 128 * sizeof(double) + frames.size() * 160 * 288 +
          3 * (81 * 145 + 41 * 73) * 2 * sizeof(double) +
          (!image && std::any_of(frames.begin(), frames.end(),
                                 [](const FramePtr &f) { return f && !f->paperFeaturesReady; })
               ? 24 * MiB
               : 0));
  // Keep the solver's normalized origin at the centre of the optical field.
  // This changes only the coordinate basis, never the image aspect ratio.
  const bool full = frames.front() && frames.front()->fullField();
  // Tall camera fields are reduced to 80x144 for matching. Undo that
  // anisotropy before estimating rotation so yaw stays a rigid motion.
  // Restore the original thumbnail coordinates before rendering.
  double aspect = 1.;
  if (upright) {
    const auto &frame = *frames.front();
    // The optical crop can already be upright. Work in physical sample
    // proportions, irrespective of which sensor axis points along the line.
    const bool turn = frame.rotation == Rotation::CounterClockwise90;
    aspect = (80. * (turn ? frame.width : frame.height)) /
             (144. * (turn ? frame.height : frame.width));
  }
  const double shift = full ? (144. - 60.) / 2 : 72. * (1. - aspect);
  const H origin(1, 0, 0, 0, aspect, shift, 0, 0, 1);
  const H restore = origin.inv();
  const H basis = N * origin;
  std::array<H, 32> axes;
  axes.fill(basis);
  std::array<H, 32> raw;
  std::vector<FeatureImage> f;
  auto started = std::chrono::steady_clock::now();
  f.reserve(frames.size());
  for (unsigned k = 0; k < frames.size(); k++) {
    if (!frames[k] || !frames[k]->match() || frames[k]->index != input[k].index)
      throw std::runtime_error("metric_frame_identity_mismatch");
    for (double v : input[k].work.val)
      if (!std::isfinite(v))
        throw std::runtime_error("non_finite_geometry");
    // Never use image fitting to rescue a folded/invalid model transform.
    GeometryQuality numeric;
    numeric.fullField(full);
    if (numeric.accept(input[k].work, nullptr, budget))
      throw std::runtime_error("geometry_unstable");
    raw[k] = down * input[k].work * up;
    if (!image)
      f.push_back(features(frames[k]->thumbnail()));
  }
  // A fold changes the apparent paper scale, sometimes only vertically.
  // Calibrate the observation basis before solving, not the painted sheet:
  // a post-fit projective correction can drift for the rest of a long line.
  // Restore the eight frozen bases exactly. Never apply a step twice.
  // A native upright contact sensor sees a persistent perspective change
  // as ink travels across its field. Its camera fit already accounts for
  // that change. Accumulating it again as successive folds expands the line.
  PerspectiveTrend trend;
  if (upright && frames.front()->rotation == Rotation::CounterClockwise90) {
    trend.measure(frames, aspect);
    V scale(1, 1);
    for (unsigned i = 0; i < frames.size(); ++i) {
      const auto &links = frames[i]->links;
      if (continued && i < 8) {
        scale = impl_->magnification[i];
      } else if (i && links && !links->estimated && !links->ambiguous &&
                 !links->adjacent.translation && links->adjacent.count >= 10 &&
                 links->adjacent.scaleChange()) {
        const auto &m = links->adjacent.local;
        const double a = std::hypot(m(0, 0), aspect * m(1, 0));
        if (a > .8 && a < 1.2) {
          const double b = (m(0, 0) * m(1, 1) - m(1, 0) * m(0, 1)) / a;
          if (b > .8 && b < 1.2 && std::max(std::abs(a - 1.), std::abs(b - 1.)) > .022 &&
              !trend.explains({a, b}, proj(m, {40, 72}).x - 40) &&
              supportsUprightStep(frames[i]->match(), frames[i - 1]->match(), m)) {
            scale.x *= a;
            scale.y *= b;
          }
        }
      }
      if (scale.x != 1 || scale.y != 1)
        axes[i] = H(scale.x, 0, 0, 0, scale.y, 0, 0, 0, 1) * basis;
      if (frames.size() == 32 && i >= 24)
        impl_->magnification[i - 24] = scale;
    }
  }
  if (full && source == Source::Model) {
    // A weak pair should not replace reliable full-frame measurements
    // elsewhere. Only use the network's relative step across missing links.
    for (unsigned i = 1; i < frames.size(); ++i) {
      const auto &links = frames[i]->links;
      const H step =
          links && !links->ambiguous && (links->adjacent.translation || links->adjacent.count >= 6)
              ? links->adjacent.rigidStep(frames[i]->thumbnailHeight())
              : input[i - 1].work.inv() * input[i].work;
      raw[i] = raw[i - 1] * down * step * up;
    }
  }
  auto binary = image ? std::vector<BinaryFeatures>{} : descriptorImages(frames);
  auto described = std::chrono::steady_clock::now();
  std::vector<Edge> edges;
  if (!image) {
    edges = matchFeatures(f, raw, binary);
    if (full)
      for (auto &edge : edges) {
        for (auto &v : edge.a)
          v = proj(basis * Ni, v);
        for (auto &v : edge.b)
          v = proj(basis * Ni, v);
      }
  }
  if (hybrid) {
    // Reuse the measured displacements. No AKAZE task or speculative model
    // inference is needed when every adjacent link is unambiguous.
    for (unsigned i = 1; i < frames.size(); ++i) {
      const auto &links = frames[i]->links;
      if (!links || (!links->adjacent.translation && links->adjacent.count < 6)) {
        if (image && !(full && continued && i < 8))
          throw std::runtime_error("missing_paper_link");
        continue;
      }
      for (int distance : {1,2}) {
        auto &link = distance == 1 ? links->adjacent : links->skip;
        if (i < unsigned(distance) || !link.count) continue;
        // Supplement missing model-window constraints with verified patches.
        if (!image && !full && std::any_of(edges.begin(), edges.end(), [&](const Edge &e) {
              return !e.line && e.i == int(i) && e.j == int(i) - distance;
            }))
          continue;
        Edge edge{};
        edge.i = i;
        edge.j = i - distance;
        for (unsigned k = 0; k < link.count; ++k) {
          edge.a.push_back(proj(axes[i], link.matches[k].from));
          edge.b.push_back(proj(axes[i - distance], link.matches[k].to));
        }
        edges.push_back(std::move(edge));
      }
    }
  }
  auto matched = std::chrono::steady_clock::now();
  impl_->timing = {};
  impl_->timing.featuresMs = std::chrono::duration<double, std::milli>(described - started).count();
  impl_->timing.matchingMs = std::chrono::duration<double, std::milli>(matched - described).count();
  for (const auto &e : edges) {
    if (e.line)
      ++impl_->timing.lineEdges;
    else
      ++impl_->timing.pointEdges;
  }
  if (!hybrid && !impl_->solver.initialized && !impl_->bypass) {
    unsigned pointEdges = 0, points = 0;
    for (const auto &edge : edges)
      if (!edge.line) {
        ++pointEdges;
        points += edge.a.size();
      }
    // A few isolated matches cannot identify a paper projection. Keep the
    // original model for the WHOLE scan rather than switch gauges midway.
    impl_->bypass = input.size() < 12 || pointEdges < 12 || points < 80;
  }
  std::vector<Pose> out;
  double residualSlope = impl_->level(1, 0);
  if (hybrid && continued) {
    if (impl_->tailCount != 8 || frames.size() <= 8)
      throw std::runtime_error("missing_paper_overlap");
    for (unsigned k = 0; k < 8; ++k)
      if (input[k].index != impl_->tail[k].index)
        throw std::runtime_error("stale_paper_overlap");
  }
  if (impl_->bypass) {
    out = input;
  } else {
    impl_->solver.hybrid = hybrid;
    impl_->solver.nativePortrait = upright && frames.front()->rotation == Rotation::None;
    impl_->solver.upright = upright || (image && frames.front()->rotation == Rotation::CounterClockwise90);
    impl_->solver.iterations = 0;
    const bool first = !impl_->solver.initialized;
    // An underconstrained first model window still establishes a paper
    // coordinate system. Later windows can fit the camera again.
    if (full || upright)
      for (unsigned i = 0; i < input.size(); ++i)
        raw[i] = origin * raw[i] * restore;
    if (full && hybrid && frames.size() > 8 && impl_->solver.initialized &&
        std::any_of(frames.begin() + 8, frames.end(),
                    [](const FramePtr &f) { return f->links && f->links->adjacent.translation; })) {
      // A rule measures travel at the optical centre. Express this
      // translation on the estimated plane before propagating the step.
      const H plane = camera(impl_->solver.initial) * N;
      const H inverse = plane.inv();
      H old = raw[7];
      for (unsigned i = 8; i < frames.size(); ++i) {
        H step = old.inv() * raw[i];
        old = raw[i];
        const auto &links = frames[i]->links;
        if (links && links->adjacent.translation) {
          const V d = proj(plane * step, grid.back()) - proj(plane, grid.back());
          step = inverse * H(1, 0, d.x, 0, 1, d.y, 0, 0, 1) * plane;
        }
        raw[i] = raw[i - 1] * step;
      }
    }
    auto state = impl_->solver.fit(raw, input.size(), edges);
    const auto coarseFinished = std::chrono::steady_clock::now();
    auto fine = precisionImages(frames);
    auto &solver = impl_->solver;
    solver.headings.clear();
    if (solver.nativePortrait && image && !first && (solver.hasPaperAxis || impl_->textAxis) &&
        std::none_of(frames.begin() + 7, frames.end(), [](const FramePtr &frame) {
          return !frame->links || frame->links->estimated || frame->links->ambiguous;
        })) {
      // Constrain only fresh poses, in the original sheet coordinates.
      // A single observed rule cannot change the direction of a scan.
      V normal(solver.gauge(1, 0), solver.gauge(1, 1));
      normal /= cv::norm(normal);
      std::vector<Obs> rules;
      std::vector<double> tilt;
      for (unsigned i = 8; i < frames.size(); ++i) {
        V a, b;
        if (!contactRule(frames[i]->thumbnail(), a, b))
          continue;
        Obs o{};
        o.i = i;
        o.type = 6;
        o.a[0] = proj(axes[i], a);
        o.a[1] = proj(axes[i], b);
        o.b[0] = normal;
        const V d = world(state, i, o.a[1]) - world(state, i, o.a[0]);
        const double angle = normal.dot(d) / cv::norm(d);
        if (std::abs(angle) < .10) {
          rules.push_back(o);
          tilt.push_back(angle);
        }
      }
      if (tilt.size() >= 4) {
        const double median = Solver::median(tilt);
        for (unsigned i = 0; i < tilt.size(); ++i)
          if (std::abs(tilt[i] - median) < .025)
            solver.headings.push_back(rules[i]);
        if (solver.headings.size() < 4 || 3 * solver.headings.size() < 2 * tilt.size())
          solver.headings.clear();
        else {
          solver.hasPaperAxis = true;
          // A shared physical line also constrains transverse travel.
          // Require overlap of the observed segments and reject a row
          // change. Never bridge an unsupported step or a blank estimate.
          const auto count = solver.headings.size();
          for (unsigned i = 1; i < count; ++i) {
            const auto &l = solver.headings[i - 1], &r = solver.headings[i];
            if (r.i != l.i + 1)
              continue;
            const V a = world(state, l.i, l.a[1]), b = world(state, r.i, r.a[0]);
            const V d = a - b;
            if (d.x * normal.y - d.y * normal.x < .15 || std::abs(normal.dot(d)) > .025)
              continue;
            Obs pair{};
            pair.type = 7;
            pair.j = l.i;
            pair.i = r.i;
            pair.a[0] = l.a[1];
            pair.a[1] = r.a[0];
            pair.b[0] = normal;
            solver.headings.push_back(pair);
          }
        }
      }
    }
    if (!first && (full || (upright && !solver.nativePortrait)) &&
        solver.hasPaperAxis && fine.size() == input.size()) {
      // A long line already witnessed on the page can constrain cumulative
      // rotation. Require consistent support on both sides of the overlap.
      const V axis(solver.gauge(1, 0), solver.gauge(1, 1));
      const auto normal = axis / cv::norm(axis);
      unsigned shared = 0;
      for (unsigned i = 0; i < fine.size(); i += 3) {
        std::vector<cv::Vec4f> lines;
        cv::createLineSegmentDetector(cv::LSD_REFINE_STD)->detect(fine[i], lines);
        double longest = 80;
        Obs best{};
        for (auto l : lines) {
          V a(l[0], l[1]), b(l[2], l[3]);
          const double length = cv::norm(b - a);
          if (length <= longest)
            continue;
          a = proj(basis * down, a);
          b = proj(basis * down, b);
          const V d = world(state, i, b) - world(state, i, a);
          if (std::abs(normal.dot(d)) > .045 * cv::norm(d))
            continue;
          best.type = 6;
          best.i = i;
          best.a[0] = a;
          best.a[1] = b;
          best.b[0] = normal;
          longest = length;
        }
        if (best.type == 6) {
          if (i < 8)
            ++shared;
          else
            solver.headings.push_back(best);
        }
      }
      if (shared < 2 || solver.headings.size() < 3)
        solver.headings.clear();
    }
    // A printed baseline must never pull two disjoint text columns
    // together across rules, a blank gap or an unverified motion link.
    // Keep the measured rule geometry intact in these windows.
    if (!first && (full || upright) && image && fine.size() == frames.size() && fine.size() >= 16 &&
        solver.headings.empty() &&
        std::all_of(frames.begin() + 7, frames.end(), [&](const FramePtr &f) {
          if (!f->links || f->links->ambiguous || f->links->estimated || f->links->ruleTravel)
            return false;
          return f->links->adjacent.count >= 6 || f->links->adjacent.translation;
        })) {
      Baseline lines;
      std::vector<Obs> measured;
      if (lines.collect(state, fine, axes, solver.gauge, 0, false, upright, measured) &&
          measured.size() >= 2 && std::abs(lines.slope) < .08)
        solver.headings.insert(solver.headings.end(), measured.begin(), measured.end());
    }
    // Direct measurements across several consecutive steps limit accumulated
    // orientation error. Bridge sparse runs to earlier ink, also across the
    // frozen boundary. Use the same bounded fine images as native refinement.
    if (full && fine.size() == input.size()) {
      const H toFine = up * basis.inv();
      for (unsigned i = std::max(4u, state.fixedGeometry); i < fine.size(); ++i) {
        const auto &prev = frames[i - 1]->links;
        const auto &link = frames[i]->links;
        const bool sparse = !prev || prev->ambiguous || prev->adjacent.translation || !link ||
                            link->ambiguous || link->adjacent.translation;
        if (!sparse)
          continue;
        const unsigned j = i - 4;
        const H map = toFine * frameTransform(state, j).inv() * frameTransform(state, i) * basis * down;
        PaperLink span;
        if (!ImageMotion::measureSpan(fine[i], fine[j], map, span))
          continue;
        Edge e{};
        e.i = i;
        e.j = j;
        for (unsigned k = 0; k < span.count; k++) {
          e.a.push_back(proj(basis * down, span.matches[k].from));
          e.b.push_back(proj(basis * down, span.matches[k].to));
        }
        edges.push_back(std::move(e));
      }
    }
    auto refined = refinePrecision(edges, fine, state, axes, full ? &frames : nullptr, solver.nativePortrait);
    impl_->timing.refinedObservations = refined;
    if (refined) {
      // Refine perspective with the measured subpixel observations only
      // on sufficiently long, well-constrained windows. The eight overlap
      // transforms are constants even if the camera estimate changes.
      // A native portrait crop also needs the refined camera fit. At
      // high travel its narrow overlap can bias the coarse estimate.
      const bool refit = (full || solver.nativePortrait || trend.active) && refined >= 100 && input.size() >= 16;
      impl_->solver.optimize(state, edges, raw, input.size(), first ? 1 : 8, refit, true);
      impl_->solver.initial = state.c;
      if (input.size() == 32)
        for (unsigned k = 0; k < 8; ++k) {
          impl_->solver.frozen[k] = state.m[24 + k];
          impl_->solver.frozenGeometry[k] = frameTransform(state, 24 + k);
        }
    }
    if (first && hybrid && input.size() >= 3 && fine.size() == input.size()) {
      // An image-only solve has no external paper axis. Orient the global
      // gauge once from the measured centre trajectory. Never rotate a
      // committed overlap, or suppress the relative yaw of individual frames.
      auto &gauge = impl_->solver.gauge;
      const auto origin = proj(gauge, world(state, 0, V()));
      const auto travel = proj(gauge, world(state, int(input.size()) - 1, V())) - origin;
      const double length = cv::norm(travel);
      if (length > 12 && travel.x > 0) {
        // The scan direction can be oblique even with perfectly straight
        // print. Prefer repeated page lines to the hand's trajectory.
        double heading = (image || full) ? std::atan2(travel.y, travel.x) : 0.;
        std::vector<double> angles, oblique;
        unsigned obliqueFrames = 0;
        for (unsigned i = 0; i < input.size(); i += 2) {
          const auto map = gauge * frameTransform(state, i) * axes[i] * (full ? down : H::eye());
          std::vector<std::array<V, 2>> lines;
          bool steepOnly = false;
          if (image && solver.nativePortrait) {
            V a, b;
            if (contactRule(frames[i]->thumbnail(), a, b))
              lines.push_back({a, b});
            else if (i % 4 == 0 && angles.size() < 4) {
              // Ordinary horizontal lamp edges can look like headings.
              // Only use this fallback for a strongly oblique sheet.
              steepOnly = true;
              lines = features(frames[i]->thumbnail(), true).lines;
            }
          } else
            lines = full ? features(fine[i], true).lines :
                    image ? features(frames[i]->thumbnail(), true).lines : f[i].lines;
          bool supported = false;
          for (const auto &line : lines) {
            // Do not infer the sheet axis from a housing edge near the rim.
            if (full && (cv::norm(line[1] - line[0]) < 80 || std::min(line[0].y, line[1].y) < 16 ||
                         std::max(line[0].y, line[1].y) > 104))
              continue;
            const auto v = proj(map, line[1]) - proj(map, line[0]);
            const auto angle = std::atan2(v.y, v.x);
            const double error = .5 * Solver::wrap(2 * (angle - heading));
            if (steepOnly && std::abs(error) < .10)
              continue;
            if (std::abs(error) < .30 && cv::norm(line[1] - line[0]) >= 40)
              angles.push_back(error);
            if (std::abs(error) < .785 && cv::norm(line[1] - line[0]) > (full ? 90 : 25)) {
              oblique.push_back(error);
              supported = true;
            }
          }
          obliqueFrames += supported;
        }
        // A diagonal sweep can cross the page at a much steeper angle
        // than the print. Require several distinct views of long rules.
        if (angles.size() < 4 && obliqueFrames >= 5 && oblique.size() >= 6) {
          const double middle = Solver::median(oblique);
          unsigned votes = 0;
          for (double a : oblique)
            votes += std::abs(a - middle) < .025;
          if (votes * 4 >= oblique.size() * 3)
            angles = std::move(oblique);
        }
        if (angles.size() >= 4) {
          const double median = Solver::median(angles);
          unsigned support = 0;
          for (double angle : angles)
            support += std::abs(angle - median) < .035;
          if (support * 3 >= angles.size() * 2) {
            heading += median;
            solver.hasPaperAxis = full || upright;
          }
        }
        // An unverified join in the first window must not set a global text axis.
        unsigned estimatedLinks = 0;
        for (const auto &frame : frames)
            if (frame->links && frame->links->estimated) ++estimatedLinks;
        if ((full || upright) && image && !solver.hasPaperAxis && fine.size() >= 16 &&
            estimatedLinks * 2 < frames.size()) {
          Baseline lines;
          if (lines.collect(state, fine, axes, gauge, heading, true, upright, solver.headings)) {
            // The longer portrait baseline resolves even sub-bin slopes.
            if (!full || std::abs(lines.slope) > .002)
              heading += std::atan(lines.slope);
            impl_->textAxis = true;
          }
        }
        const double c = std::cos(heading), s = std::sin(heading);
        gauge = H(c, s, origin.x - c * origin.x - s * origin.y, -s, c,
                  origin.y + s * origin.x - c * origin.y, 0, 0, 1) *
                gauge;
      }
    }
    if (!first && image && (full || upright) && fine.size() == frames.size() && fine.size() >= 16 &&
        std::none_of(frames.begin() + 7, frames.end(), [](const FramePtr &frame) {
          return !frame->links || frame->links->ambiguous || frame->links->estimated;
        })) {
      Baseline print;
      std::vector<Obs> unused;
      if (print.collect(state, fine, axes, solver.gauge, 0, true, upright, unused, true) &&
          std::abs(print.slope) < .12)
        residualSlope = -print.slope / aspect;
    }
    impl_->timing.iterations = impl_->solver.iterations;
    impl_->timing.solvingMs =
        std::chrono::duration<double, std::milli>(coarseFinished - matched).count();
    impl_->timing.precisionMs =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - coarseFinished)
            .count();
    out.reserve(input.size());
    for (unsigned k = 0; k < input.size(); k++) {
      auto work = up * restore * impl_->solver.gauge * frameTransform(state, k) * axes[k] * down;
      out.push_back({input[k].index, work});
    }
  }
  if (image && (full || upright) && !impl_->bypass && continued && out.size() > 8) {
    // Keep the first eight poses exactly where the previous window put
    // them. New columns continue from its leading edge. A new heading
    // needs two independently supported long lines in this window.
    auto &level = impl_->level;
    const V leading(upright && !uprightPaper ? 36 : 151, frames.front()->thumbnailHeight());
    V join = proj(out[7].work, leading);
    const double initial = level(1, 0), base = level(1, 2);
    const double target = residualSlope;
    for (unsigned i = 0; i < 8; ++i)
      out[i] = impl_->tail[i];
    for (unsigned i = 8; i < out.size(); ++i) {
      const double x = proj(out[i].work, leading).x;
      const double d = x - join.x;
      // Integrate a linear transition over the next optical field.
      // Its local tangent matches both adjacent views at the seam.
      const double t = std::max(0., std::min(1., d / 144.));
      const double slope = initial + (target - initial) * t;
      const double offset = base + (initial - slope) * (join.x + 72 * t);
      level = H(1, 0, 0, slope, 1, offset, 0, 0, 1);
      out[i].work = level * out[i].work;
    }
  }
  impl_->tailCount = input.size() == 32 ? 8 : 0;
  for (unsigned k = 0; k < impl_->tailCount; k++)
    impl_->tail[k] = out[24 + k];
  impl_->next = input.front().index + 24;
  return out;
}
void MetricMotion::clear() { impl_.reset(); }
} // namespace pen::stream
