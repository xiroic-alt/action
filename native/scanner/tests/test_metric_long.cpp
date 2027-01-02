// Deterministic long-paper fixture. Only the current 32/24/8 frame owners live;
// the reference page is synthetic and never shipped with the scanner worker.
#include "metric_motion.hpp"
#include "image_motion.hpp"
#include <cmath>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>
#include <opencv2/imgproc.hpp>
using namespace pen::stream;
using Json = nlohmann::json;
using H = cv::Matx33d;
static void need(bool okay, const char *why) {
  if (!okay)
    throw std::runtime_error(why);
}
static H truth(unsigned i) {
  const H n(1. / 80, 0, -.5, 0, 1. / 80, -.9, 0, 0, 1), gauge(80, 0, 100, 0, 80, 125, 0, 0, 1);
  const double angle = .04 * std::sin(i * .013), scale = std::exp(.007 * std::sin(i * .03));
  const H motion(scale * std::cos(angle), -scale * std::sin(angle), .065 * i,
                 scale * std::sin(angle), scale * std::cos(angle), .0015 * std::sin(i * .011), 0, 0,
                 1);
  const H camera(std::exp(.025), .035, 0, 0, std::exp(-.025), 0, .09 + .003 * std::sin(i * .01),
                 .025, 1);
  return gauge * motion * camera * n;
}
static cv::Point2d project(const H &h, cv::Point2d p) {
  auto q = h * cv::Vec3d(p.x, p.y, 1);
  return {q[0] / q[2], q[1] / q[2]};
}
int main(int argc, char **argv) {
  try {
    const unsigned count = argc > 1 ? std::stoul(argv[1]) : 512;
    need(count >= 64 && count <= 2048, "long fixture frame range");
    const std::string output = argc > 2 ? argv[2] : "";
    cv::Mat paper(360, count * 7 + 600, CV_8UC1);
    cv::RNG rng(420512);
    rng.fill(paper, cv::RNG::NORMAL, 210, 3);
    for (int x = 10; x < paper.cols - 340; x += 340) {
      cv::rectangle(paper, {x, 40, 320, 65}, cv::Scalar(25), -1);
      cv::putText(paper, "ASSEMBLY " + std::to_string(x / 340), {x + 8, 82},
                  cv::FONT_HERSHEY_SIMPLEX, .65, cv::Scalar(240), 2);
      cv::putText(paper, "Continuous text " + std::to_string(x), {x + 8, 140},
                  cv::FONT_HERSHEY_SIMPLEX, .55, cv::Scalar(30), 1);
      cv::rectangle(paper, {x, 170, 320, 40}, cv::Scalar(30), 2);
    }
    // A separate dense page exercises forced switches; the baseline with
    // long empty rules must be allowed to request model assistance.
    if (argc > 4 && std::string(argv[4])=="dense") {
      for (int x=0; x+160<paper.cols; x+=134)
        cv::putText(paper, std::to_string(x)+" Text line", {x, 160},
                    cv::FONT_HERSHEY_SIMPLEX, .6, cv::Scalar(25), 2);
    }
    const H up(2, 0, .5, 0, 2, .5, 0, 0, 1), down = up.inv();
    const H toModel = rawToWork(180, 324, Rotation::None, 80, 144),
            toWork = rawToWork(180, 324, Rotation::None);
    const H enlarge = toWork.inv();
    auto budget = std::make_shared<Budget>(Limits{});
    const std::string mode = argc > 3 ? argv[3] : "legacy";
    ImageMotion observer;
    if (mode != "legacy" && mode != "image" && mode != "alternate" &&
        mode != "reverse" && mode != "auto" && mode != "model")
      throw std::runtime_error("unknown long replay mode");
    unsigned imageWindows = 0, weak = 0;
    MetricMotion metric;
    MemoryCanvas canvas(budget);
    GeometryQuality quality;
    quality.verifyTranslation(mode != "legacy");
    std::vector<FramePtr> frames;
    std::vector<Pose> frozen;
    unsigned loaded = 0, committed = 0, windows = 0, peakOwners = 0;
    auto began = std::chrono::steady_clock::now();
    for (unsigned start = 0; start < count; start += 24) {
      const unsigned length = std::min(32u, count - start);
      while (frames.size() < length) {
        auto f = std::make_shared<Frame>();
        f->budget = budget;
        ++budget->frameCount;
        f->index = loaded;
        f->width = 180;
        f->height = 324;
        cv::Mat raster;
        cv::warpPerspective(paper, raster, (truth(loaded) * toModel).inv(), {180, 324},
                            cv::INTER_LINEAR, cv::BORDER_CONSTANT, cv::Scalar(210));
        raster.convertTo(raster, CV_8U, .94 + .035 * std::sin(loaded * .021), 2);
        f->storage.allocate(180 * 324, budget, budget->frames);
        std::memcpy(f->y(), raster.data, 180 * 324);
        cv::Mat small;
        resizeCamera(raster, small, 80, 144);
        f->model.allocate(80 * 144, budget, budget->other);
        std::memcpy(f->match(), small.data, 80 * 144);
        if (mode != "legacy") {
          observer.observe(*f);
          if (f->links && f->links->ambiguous) ++weak;
        }
        frames.push_back(std::move(f));
        ++loaded;
      }
      peakOwners = std::max(peakOwners, budget->frameCount.load());
      need(peakOwners <= 32, "long scan retained retired frame owners");
      std::vector<Pose> input;
      for (unsigned k = 0; k < length && mode != "image"; ++k) {
        H h = up * truth(start + k) * down;
        h(0, 2) += 2 * std::sin((start + k) * .35);
        h(1, 2) += 1.5 * std::sin((start + k) * .23);
        input.push_back({start + k, h});
      }
      bool useImage = mode == "image" || mode == "auto" ||
          (mode == "alternate" && windows%2==0) || (mode == "reverse" && windows%2!=0);
      std::vector<Pose> direct;
      if (useImage && !ImageMotion::propose(frames,direct)) {
        if (mode != "auto") throw std::runtime_error("weak image window " + std::to_string(start) +
                                                     " weak links " + std::to_string(weak));
        useImage = false;
      }
      auto source = mode=="legacy" ? MetricMotion::Source::Legacy :
                    useImage ? MetricMotion::Source::Image : MetricMotion::Source::Model;
      imageWindows += useImage;
      auto poses = metric.fit(useImage ? direct : input, frames, budget, source);
      need(metric.active(), "long paper evidence");
      for (unsigned k = 0; k < length; ++k) {
        if (start + k < frozen.size())
          need(std::memcmp(frozen[start + k].work.val, poses[k].work.val, sizeof(H)) == 0,
               "long overlap changed");
        else
          frozen.push_back(poses[k]);
      }
      const unsigned paint = start + length == count ? length : 24;
      for (unsigned k = 0; k < paint; ++k) {
        need(!quality.accept(poses[k].work, frames[k]->match(), budget),
             "long geometric/image consistency");
        cv::Mat raster(324, 180, CV_8UC1, frames[k]->y());
        need(canvas.draw(raster, enlarge * poses[k].work * toWork, toWork, committed == 0),
             "long canvas draw");
        ++committed;
      }
      ++windows;
      if (start + length == count)
        break;
      frames.erase(frames.begin(), frames.begin() + 24);
      need(frames.size() == 8 && budget->frameCount == 8, "long scan overlap retirement");
    }
    double squared = 0, largest = 0, boundaryLargest = 0, entryLargest = 0, drift = 0;
    unsigned samples = 0;
    Json frameErrors = Json::array();
    for (unsigned i = 1; i < count; ++i) {
      const H expected = (up * truth(i - 1) * down).inv() * (up * truth(i) * down);
      const H actual = frozen[i - 1].work.inv() * frozen[i].work;
      double frameLargest = 0;
      for (const cv::Point2d p :
           std::array<cv::Point2d, 5>{{{24, 32}, {136, 32}, {24, 248}, {136, 248}, {80, 144}}}) {
        const double error = 1.125 * cv::norm(project(expected, p) - project(actual, p));
        squared += error * error;
        ++samples;
        largest = std::max(largest, error);
        frameLargest = std::max(frameLargest, error);
        if (i >= 32 && i % 24 == 8)
          entryLargest = std::max(entryLargest, error);
        if (i % 24 == 0)
          boundaryLargest = std::max(boundaryLargest, error);
      }
      // Compare displacements on the flat page. Extrapolating the inverse
      // camera transform across the whole page would cross its horizon.
      const cv::Point2d centre(80, 144);
      const auto actualDelta = project(frozen[i].work, centre) - project(frozen[0].work, centre);
      const auto trueDelta = project(up * truth(i) * down, centre) - project(up * truth(0) * down, centre);
      drift = std::max(drift, 1.125 * cv::norm(actualDelta - trueDelta));
      if (frameLargest > .75)
        frameErrors.push_back({{"frame", i}, {"error", frameLargest}, {"boundary", i % 24 == 0}});
    }
    const double rms = std::sqrt(squared / samples);
    need(committed == count && frozen.size() == count, "long content lost frames");
    const bool aligned = rms < .75 && largest < 3 && boundaryLargest < 2 &&
                         (mode == "legacy" || entryLargest < 2);
    auto bounds = canvas.bounds();
    if (!output.empty()) {
      std::ofstream image(output + ".pgm", std::ios::binary);
      image << "P5\n" << bounds.width << " " << bounds.height << "\n255\n";
      std::vector<uint8_t> row(bounds.width), mask(bounds.width);
      for (int y = 0; y < bounds.height; ++y) {
        need(canvas.row(y, row.data(), mask.data(), row.size()) == Code::Ok, "long row read");
        image.write((char *)row.data(), row.size());
      }
    }
    const auto wall =
        std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - began).count();
    frames.clear();
    metric.clear();
    quality.clear();
    canvas.clear();
    need(!budget->frameCount && !budget->frames && !budget->canvas && !budget->other,
         "long resource release");
    Json report = {{"synthetic", true},
                   {"frames", count},
                   {"windows", windows},{"image_windows",imageWindows},{"weak",weak},{"mode",mode},
                   {"committed", committed},
                   {"peak_frame_owners", peakOwners},
                   {"native_rms", rms},
                   {"alignment_outliers", frameErrors},
                   {"max_native_error", largest},
                   {"max_window_boundary_error", boundaryLargest},
                   {"max_new_frame_error", entryLargest},
                   {"max_centre_drift", drift},
                   {"wall_ms", wall},
                   {"released", true},
                   {"all_passed", aligned},
                   {"bounds", {bounds.x, bounds.y, bounds.width, bounds.height}}};
    if (!output.empty())
      std::ofstream(output + ".json") << report.dump(2) << '\n';
    std::cout << report.dump() << '\n';
    need(aligned, "long content alignment drift or boundary jump");
    return 0;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
