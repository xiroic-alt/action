#include "metric_motion.hpp"
#include <cmath>
#include <iostream>
#include <limits>
#include <opencv2/imgproc.hpp>
#include <stdexcept>
using namespace pen::stream;
static void require(bool value, const char *why) {
  if (!value)
    throw std::runtime_error(why);
}
static FramePtr frame(const std::shared_ptr<Budget> &budget, unsigned index, const cv::Mat &image) {
  auto f = std::make_shared<Frame>();
  f->budget = budget;
  ++budget->frameCount;
  f->index = index;
  f->model.allocate(80 * 144, budget, budget->other);
  std::memcpy(f->match(), image.data, 80 * 144);
  return f;
}
static void boundariesAndFailures() {
  auto budget = std::make_shared<Budget>(Limits{});
  cv::Mat blank(144, 80, CV_8UC1, cv::Scalar(210));
  {
    MetricMotion motion;
    std::vector<Pose> input;
    std::vector<FramePtr> frames;
    for (unsigned i = 0; i < 32; ++i) {
      input.push_back({i, cv::Matx33d(1, 0, double(i) * 2, 0, 1, 0, 0, 0, 1)});
      frames.push_back(frame(budget, i, blank));
    }
    auto out = motion.fit(input, frames, budget);
    require(!motion.active(), "blank cannot calibrate a paper projection");
    for (unsigned i = 0; i < 32; ++i)
      require(cv::norm(cv::Mat(out[i].work), cv::Mat(input[i].work)) == 0,
              "no-evidence fallback retains model");
    require(motion.tail().size() == 8 && motion.tail().front().index == 24,
            "exact eight-frame tail");
    auto before = budget->other.load();
    bool failed = false;
    try {
      motion.fit(input, frames, budget);
    } catch (const std::exception &) {
      failed = true;
    }
    require(failed && before == budget->other, "duplicate window rejected without leaking");
    motion.clear();
    require(motion.tail().empty(), "clear invalidates overlap");
    input[0].work(0, 0) = std::numeric_limits<double>::quiet_NaN();
    failed = false;
    try {
      motion.fit(input, frames, budget);
    } catch (const std::exception &) {
      failed = true;
    }
    require(failed && before == budget->other, "NaN model rejected without leaking");
    motion.clear();
    input[0].work = cv::Matx33d(-1, 0, 80, 0, 1, 0, 0, 0, 1);
    failed = false;
    try {
      motion.fit(input, frames, budget);
    } catch (const std::exception &) {
      failed = true;
    }
    require(failed && before == budget->other, "reflected model cannot be rescued");
    motion.clear();
    input[0].work = cv::Matx33d::eye();
    frames[7]->index = 8;
    failed = false;
    try {
      motion.fit(input, frames, budget);
    } catch (const std::exception &) {
      failed = true;
    }
    require(failed && before == budget->other, "stale frame identity rejected");
  }
  require(!budget->other && !budget->frameCount, "all scratch and inputs released");
  Limits limited;
  limited.memoryProbe = [] { return SystemMemory{1024 * MiB, 64 * MiB, true}; };
  auto low = std::make_shared<Budget>(limited);
  std::vector<Pose> input{{0, cv::Matx33d::eye()}, {1, cv::Matx33d::eye()}};
  std::vector<FramePtr> frames{frame(low, 0, blank), frame(low, 1, blank)};
  low->limits.allocationProbe = [](std::size_t) { return false; };
  MetricMotion denied;
  bool failed = false;
  try {
    denied.fit(input, frames, low);
  } catch (const MemoryError &) {
    failed = true;
  }
  require(failed, "window respects dynamic admission and failure injection");
  frames.clear();
  denied.clear();
  require(!low->other && !low->frameCount, "denied window has no retained source");
}
static void rotatingPaper(bool scaleChanges = false, bool modelDrift = false) {
  auto budget = std::make_shared<Budget>(Limits{});
  const cv::Matx33d N(1. / 80, 0, -.5, 0, 1. / 80, -.9, 0, 0, 1), up(2, 0, .5, 0, 2, .5, 0, 0, 1),
      down = up.inv();
  const cv::Matx33d camera(exp(.025), .035, 0, 0, exp(-.025), 0, .09, .025, 1),
      gauge(80, 0, 100, 0, 80, 110, 0, 0, 1);
  cv::Mat paper(360, 900, CV_8UC1, cv::Scalar(210));
  cv::RNG rng(503032);
  for (int i = 0; i < 1000; ++i)
    cv::circle(paper, {rng.uniform(2, 898), rng.uniform(2, 358)}, rng.uniform(1, 3),
               cv::Scalar(rng.uniform(20, 110)), -1);
  cv::putText(paper, "Paper yaw: continuous text and borders", {24, 105}, cv::FONT_HERSHEY_SIMPLEX,
              .65, cv::Scalar(20), 2);
  cv::line(paper, {25, 170}, {850, 170}, cv::Scalar(20), 2);
  if (modelDrift) {
    cv::rectangle(paper, {10, 40, 875, 65}, cv::Scalar(25), -1);
    cv::putText(paper, "ASSEMBLY LANGUAGE: continuous letters", {24, 85}, cv::FONT_HERSHEY_SIMPLEX,
                .72, cv::Scalar(240), 2);
  }
  std::vector<Pose> raw;
  std::vector<Pose> truth;
  std::vector<FramePtr> all;
  for (unsigned i = 0; i < 70; ++i) {
    double a = .002 * i;
    cv::Matx33d E(cos(a), -sin(a), .08 * i, sin(a), cos(a), .002 * i, 0, 0, 1);
    if (scaleChanges) {
      double scale = exp(.012 * sin(.17 * i));
      E(0, 0) *= scale;
      E(0, 1) *= scale;
      E(1, 0) *= scale;
      E(1, 1) *= scale;
    }
    auto h = gauge * E * camera * N;
    cv::Mat im;
    cv::warpPerspective(paper, im, h.inv(), {80, 144}, cv::INTER_LINEAR, cv::BORDER_CONSTANT,
                        cv::Scalar(210));
    raw.push_back({i, up * h * down});
    truth.push_back(raw.back());
    if (modelDrift) {
      raw.back().work(0, 2) += 4 * sin(.35 * i);
      raw.back().work(1, 2) += 3 * sin(.23 * i);
    }
    if (scaleChanges) {
      const cv::Matx33d nativeToModel(1 / 2.25, 0, -.625 / 2.25, 0, 1 / 2.25, -.625 / 2.25, 0, 0,
                                      1);
      cv::Mat raw;
      cv::warpPerspective(paper, raw, (h * nativeToModel).inv(), {180, 324}, cv::INTER_LINEAR,
                          cv::BORDER_CONSTANT, cv::Scalar(210));
      resizeCamera(raw, im, 80, 144);
      auto f = frame(budget, i, im);
      f->width = 180;
      f->height = 324;
      f->storage.allocate(180 * 324, budget, budget->frames);
      std::memcpy(f->y(), raw.data, 180 * 324);
      all.push_back(f);
    } else
      all.push_back(frame(budget, i, im));
  }
  MetricMotion motion;
  std::vector<Pose> frozen;
  std::vector<const uint8_t *> featureOwners(all.size(), nullptr);
  for (unsigned start : {0, 24, 48}) {
    unsigned count = std::min(32u, 70 - start);
    std::vector<Pose> input(raw.begin() + start, raw.begin() + start + count);
    std::vector<FramePtr> frames(all.begin() + start, all.begin() + start + count);
    auto out = motion.fit(input, frames, budget);
    require(motion.active(), "textured yaw uses common paper geometry");
    for (unsigned k = 0; k < count; ++k) {
      if (featureOwners[start + k])
        require(frames[k]->paperFeatures.bytes() == featureOwners[start + k],
                "overlap reuses original compact feature owner");
      if (frames[k]->paperFeatureCount)
        featureOwners[start + k] = frames[k]->paperFeatures.bytes();
      if (start + k < frozen.size())
        require(std::memcmp(out[k].work.val, frozen[start + k].work.val, sizeof(cv::Matx33d)) == 0,
                "future windows cannot modify frozen poses");
      else
        frozen.push_back(out[k]);
    }
  }
  GeometryQuality quality;
  if (scaleChanges) {
    double squared = 0;
    unsigned samples = 0;
    for (unsigned i = 1; i < 70; ++i) {
      const auto expected = truth[i - 1].work.inv() * truth[i].work;
      const auto actual = frozen[i - 1].work.inv() * frozen[i].work;
      for (const cv::Point2d p :
           std::array<cv::Point2d, 5>{{{24, 32}, {136, 32}, {24, 248}, {136, 248}, {80, 144}}}) {
        const auto a = expected * cv::Vec3d(p.x, p.y, 1), b = actual * cv::Vec3d(p.x, p.y, 1);
        const double dx = a[0] / a[2] - b[0] / b[2], dy = a[1] / a[2] - b[1] / b[2];
        squared += dx * dx + dy * dy;
        ++samples;
      }
    }
    const double rms = std::sqrt(squared / samples);
    require(rms < .89, "observed scale changes must retain subpixel native alignment");
    std::cout << (modelDrift ? "header_model_drift_native_rms=" : "scale_change_native_rms=")
              << rms * 1.125 << '\n';
  }
  for (unsigned i = 0; i < 70; ++i)
    require(!quality.accept(frozen[i].work, all[i]->match(), budget),
            "all synthetic yaw frames pass unchanged geometry checks");
  quality.clear();
  all.clear();
  motion.clear();
  require(!budget->other && !budget->frameCount,
          "yaw scan owns no full originals and releases scratch");
}
int main() {
  try {
    boundariesAndFailures();
    rotatingPaper();
    rotatingPaper(true);
    rotatingPaper(true, true);
    std::cout << "METRIC_PAPER_WINDOW_FROZEN_YAW_FAILURES_AND_RELEASE_OK\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
