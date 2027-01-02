// White-box numerical checks: compare analytic derivatives to central finite
// differences and registration to independently warped synthetic images.
#include "../engine/src/metric_motion.cpp"
#include <iostream>
using namespace pen::stream;
static void need(bool ok, const char *why) {
  if (!ok)
    throw std::runtime_error(why);
}
static void derivatives() {
  cv::RNG rng(1209);
  double largest = 0;
  for (bool anchors : {false, true})
    for (int width : {3, 4})
      for (bool cameraFree : {false, true})
        for (int trial = 0; trial < 24; ++trial) {
          State s{};
          s.c = {.12, -.02, .08, -.03};
          std::array<H, 32> raw;
          for (int i = 0; i < 32; ++i) {
            s.m[i] = {i * .01, i * .1, i * .002, width == 4 ? .005 * sin(i) : 0};
            raw[i] =
                H(cos(i * .01), -sin(i * .01), i * 4, sin(i * .01), cos(i * .01), i * .2, 0, 0, 1);
          }
          if (anchors) {
            s.fixedGeometry = 8;
            for (int i = 0; i < 8; ++i) {
              s.fixedGeometry = 0;
              s.anchors[i] = frameTransform(s, i);
              s.fixedGeometry = 8;
            }
          }
          Solver::Evaluation eval(s, raw, 32, cameraFree);
          for (int type = 0; type <= 6; ++type) {
            if (type == 4 && width != 4)
              continue;
            Obs o{};
            o.type = type;
            o.i = 11;
            o.j = type == 3 ? 10 : anchors ? 4 : 8;
            o.k = trial % 4;
            for (int k = 0; k < 2; ++k) {
              o.a[k] = {rng.uniform(-.4, .4), rng.uniform(-.8, .8)};
              o.b[k] = {rng.uniform(-.4, .4), rng.uniform(-.8, .8)};
            }
            int fixed = anchors ? 8 : cameraFree ? 1 : 8, ks[12], used = 0;
            if (cameraFree) {
              if (type == 2)
                ks[used++] = o.k;
              else if (type != 4)
                for (int k = 0; k < 4; ++k)
                  ks[used++] = k;
            }
            if (type == 4)
              ks[used++] = (cameraFree ? 4 : 0) + width * (o.i - fixed) + 3;
            else if (type != 2)
              for (int i : {o.i, o.j})
                if (i >= fixed)
                  for (int k = 0; k < width; ++k)
                    ks[used++] = (cameraFree ? 4 : 0) + width * (i - fixed) + k;
            std::sort(ks, ks + used);
            double jac[4][12]{};
            eval.jacobian(o, ks, used, fixed, cameraFree, jac, width);
            for (int p = 0; p < used; ++p) {
              auto a = s, b = s;
              Solver::parameter(a, ks[p], fixed, cameraFree, width) += 1e-6;
              Solver::parameter(b, ks[p], fixed, cameraFree, width) -= 1e-6;
              auto ra = Solver::residual(o, a, raw, s.c), rb = Solver::residual(o, b, raw, s.c);
              for (int d = 0; d < Solver::dims(type); ++d) {
                double numeric = (ra[d] - rb[d]) / 2e-6, error = std::abs(numeric - jac[d][p]);
                largest = std::max(largest, error);
                need(error < 1e-5,
                     "analytic derivative disagrees with independent central difference");
              }
            }
          }
        }
  std::cout << "derivative_max_error=" << largest << '\n';
}
static void changingPlane() {
  const auto cam = [](int index) {
    return Camera{index < 32 ? .09 : .15, index < 32 ? .025 : .045, .025, index < 32 ? .035 : .015};
  };
  auto transform = [&](int i) {
    double a = .003 * i;
    return H(cos(a), -sin(a), .08 * i, sin(a), cos(a), .002 * i, 0, 0, 1) * camera(cam(i));
  };
  Solver solver;
  std::array<H, 8> previous;
  double largest = 0;
  for (int start : {0, 24}) {
    std::array<H, 32> raw;
    for (int i = 0; i < 32; ++i)
      raw[i] = transform(start + i) * N;
    std::vector<Edge> edges;
    for (int i = 1; i < 32; ++i)
      for (int distance : {1, 2, 4, 8}) {
        int j = i - distance;
        if (j < 0)
          continue;
        Edge e;
        e.i = i;
        e.j = j;
        H relative = transform(start + j).inv() * transform(start + i);
        for (double y : {-.7, -.3, .2, .6})
          for (double x : {-.3, 0., .3}) {
            V a(x, y), b = proj(relative, a);
            if (b.x < -.45 || b.x > .45 || b.y < -.85 || b.y > .85)
              continue;
            e.a.push_back(a);
            e.b.push_back(b);
          }
        if (e.a.size() >= 6)
          edges.push_back(e);
      }
    if (start) {
      auto emptySolver = solver;
      auto previous = emptySolver.initial;
      std::vector<Edge> empty;
      auto blank = emptySolver.fit(raw, 32, empty);
      need(blank.c == previous, "no point evidence cannot change the paper projection");
    }
    auto state = solver.fit(raw, 32, edges);
    if (start)
      for (int i = 0; i < 8; ++i)
        need(std::memcmp(state.anchors[i].val, previous[i].val, sizeof(H)) == 0,
             "changing a new plane cannot rewrite prior anchor geometry");
    for (int i = 0; i < 32; ++i) {
      H relative = frameTransform(state, 0).inv() * frameTransform(state, i);
      H truth = transform(start).inv() * transform(start + i);
      for (V p : std::array<V, 5>{{{-.3, -.7}, {.3, -.7}, {-.3, .6}, {.3, .6}, {0, 0}}})
        largest = std::max(largest, cv::norm(proj(relative, p) - proj(truth, p)) * 80);
    }
    previous = solver.frozenGeometry;
  }
  std::cout << "changing_plane_max_model_px=" << largest << '\n';
  need(largest < .5, "new paper plane must follow exact observations with frozen old anchors");
}
static void subpixel() {
  cv::Mat source(288, 160, CV_8UC1, cv::Scalar(210));
  cv::RNG rng(93);
  for (int i = 0; i < 500; ++i)
    cv::circle(source, {rng.uniform(4, 156), rng.uniform(4, 284)}, rng.uniform(1, 4),
               cv::Scalar(rng.uniform(20, 120)), -1);
  cv::GaussianBlur(source, source, {3, 3}, 0);
  const double angle = .025;
  H actual(cos(angle), -sin(angle), 4, sin(angle), cos(angle), -2, .0001, -.00005, 1),
      error(1, 0, -.65, 0, 1, .4, 0, 0, 1);
  cv::Mat target;
  cv::warpPerspective(source, target, actual, {160, 288}, cv::INTER_LINEAR, cv::BORDER_CONSTANT,
                      cv::Scalar(210));
  H estimate = error * actual;
  unsigned accepted = 0;
  double sum = 0;
  for (int y = 32; y < 256; y += 20)
    for (int x = 24; x < 136; x += 20) {
      V correction;
      if (fineShift(source, target, estimate, estimate.inv(), {double(x), double(y)}, correction)) {
        auto expected =
            proj(actual, {double(x), double(y)}) - proj(estimate, {double(x), double(y)});
        sum += cv::norm(correction - expected);
        ++accepted;
      }
    }
  need(accepted >= 12, "too few independent textured patches accepted");
  need(sum / accepted < .16, "subpixel correction is inaccurate");
  // The gradient stencil is a square plus four side strips, not a complete
  // outer square. Its unused corners may be outside a rotated source field.
  const double turn = .7853981633974483;
  H borderMap(cos(turn), -sin(turn), 100, sin(turn), cos(turn), 0, 0, 0, 1);
  cv::warpPerspective(source, target, borderMap, {160, 288}, cv::INTER_LINEAR, cv::BORDER_CONSTANT,
                      cv::Scalar(210));
  V borderShift;
  need(fineShift(source, target, borderMap, borderMap.inv(), {8.9, 100}, borderShift),
       "unused outer stencil corners must not reject visible source samples");
  need(cv::norm(borderShift) < .2, "border stencil preserves the true alignment");
  cv::Mat line(288, 160, CV_8UC1, cv::Scalar(210));
  cv::rectangle(line, {74, 0, 7, 288}, cv::Scalar(30), -1);
  cv::GaussianBlur(line, line, {3, 3}, 0);
  H shift(1, 0, .65, 0, 1, -.3, 0, 0, 1);
  cv::warpPerspective(line, target, shift, {160, 288}, cv::INTER_LINEAR, cv::BORDER_CONSTANT,
                      cv::Scalar(210));
  V delta;
  need(!fineShift(line, target, H::eye(), H::eye(), {75, 120}, delta),
       "aperture-ambiguous line cannot claim a 2D match");
  need(fineShift(line, target, H::eye(), H::eye(), {75, 120}, delta, {1, 0}),
       "line normal remains observable");
  need(std::abs(delta.x - .65) < .15 && delta.y == 0,
       "line correction must not invent tangential motion");
  cv::Mat blank(288, 160, CV_8UC1, cv::Scalar(210));
  delta = {};
  need(!fineShift(blank, blank, H::eye(), H::eye(), {75, 120}, delta), "blank patch cannot refine motion");
  std::cout << "subpixel_mean_error=" << sum / accepted << " patches=" << accepted << '\n';
}
static void correlation() {
  cv::RNG rng(91);
  cv::Mat pixels(144, 80, CV_8UC1);
  rng.fill(pixels, cv::RNG::UNIFORM, 10, 240);
  auto image = features(pixels);
  double maxError = 0;
  for (bool half : {false, true})
    for (int k = 0; k < 12; ++k) {
      const auto &src = half ? image.half : image.full;
      int side = half ? 5 : 9;
      cv::Mat patch, actual, reference;
      cv::getRectSubPix(src, {side, side}, {float(12.2 + k * .3), float(22.4 + k * .4)}, patch);
      cv::Rect roi(3, 5, half ? 30 : 50, half ? 40 : 70);
      if (half)
        patchNcc<5>(image, true, roi, patch, actual);
      else
        patchNcc<9>(image, false, roi, patch, actual);
      cv::matchTemplate(src(roi), patch, reference, cv::TM_CCOEFF_NORMED);
      maxError = std::max(maxError, cv::norm(actual, reference, cv::NORM_INF));
    }
  need(maxError < 2e-4, "fixed-patch correlation differs from independent OpenCV reference");
  image.releaseNcc();
  need(image.fullSum.empty() && image.halfSum.empty(), "correlation scratch retires");
  std::cout << "correlation_max_error=" << maxError << '\n';
}
int main() {
  try {
    changingPlane();
    correlation();
    derivatives();
    subpixel();
    std::cout << "METRIC_ANALYTIC_SUBPIXEL_AND_APERTURE_OK\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
