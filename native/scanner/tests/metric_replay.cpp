// Host-only replay. Real sensor fixtures stay outside Git; no capture, hardware
// access or fallback images. The manifest explicitly identifies every source.
#include "metric_motion.hpp"
#include "image_motion.hpp"
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>
using namespace pen::stream;
using Json = nlohmann::json;
static void read(const std::string &file, void *bytes, std::size_t count) {
  std::ifstream f(file, std::ios::binary);
  f.read(static_cast<char *>(bytes), count);
  if (!f || f.peek() != std::char_traits<char>::eof())
    throw std::runtime_error("missing or wrong-size fixture: " + file);
}
int main(int argc, char **argv) {
  try {
    if (argc != 4 && argc != 5) {
      std::cerr << "usage: scanner-metric-replay MANIFEST FIXTURE-DIR OUTPUT-STEM [legacy|model|auto|image]\n";
      return 2;
    }
    Json manifest;
    std::ifstream(argv[1]) >> manifest;
    const auto rows = manifest.at("frames");
    const int width = manifest.at("width"), height = manifest.at("height");
    if (rows.empty() || rows.size() > 10000 || width < 2 || height < 2 ||
        std::size_t(width) * height > 1024 * 1024)
      throw std::runtime_error("invalid replay dimensions");
    std::string dir = argv[2], out = argv[3];
    auto budget = std::make_shared<Budget>(Limits{});
    auto filename = [&](const Json &r, const char *key) {
      std::string name = r.at(key);
      if (name.empty() || name.find('/') != std::string::npos || name == "..")
        throw std::runtime_error("fixture name must be local");
      return dir + "/" + name;
    };
    const std::string mode = argc == 5 ? argv[4] : "legacy";
    if (mode!="legacy" && mode!="auto" && mode!="model" && mode!="image")
      throw std::runtime_error("invalid replay mode");
    std::array<std::shared_ptr<const PaperLinks>,8> overlap;
    ImageMotion observer;
    MetricMotion motion;
    GeometryQuality quality;
    quality.verifyTranslation(mode != "legacy");
    MemoryCanvas canvas(budget);
    std::vector<Pose> frozen;
    unsigned committed = 0, expanded = 0;
    Json windows = Json::array();
    bool failed = false;
    const auto small = rawToWork(width, height, Rotation::None);
    const cv::Matx33d enlarge(double(width) / 160, 0, (double(width) / 160 - 1) * .5, 0,
                              double(height) / 288, (double(height) / 288 - 1) * .5, 0, 0, 1);
    for (unsigned start = 0; start < rows.size() && !failed; start += 24) {
      unsigned count = std::min(std::size_t(32), rows.size() - start);
      std::vector<Pose> input;
      std::vector<FramePtr> frames;
      for (unsigned k = 0; k < count; ++k) {
        const auto &r = rows.at(start + k);
        if (r.at("index").get<unsigned>() != start + k)
          throw std::runtime_error("non-consecutive fixture");
        if (mode!="image") {
        cv::Matx33d work;
        for (unsigned j = 0; j < 9; ++j)
          work.val[j] = r.at("work").at(j);
        input.push_back({start + k, work});
        }
        auto f = std::make_shared<Frame>();
        f->budget = budget;
        ++budget->frameCount;
        f->index = start + k;
        f->model.allocate(80 * 144, budget, budget->other);
        read(filename(r, "model"), f->match(), 80 * 144);
        f->width = width;
        f->height = height;
        f->storage.allocate(std::size_t(width) * height, budget, budget->frames);
        read(filename(r, r.contains("capture") ? "capture" : "source"), f->y(),
             std::size_t(width) * height);
        if (r.contains("tone")) {
          f->darkPaper.paper = r.at("tone").at(0);
          f->darkPaper.target = r.at("tone").at(1);
        }

        if (mode != "legacy") {
          if (k<8 && start) f->links = overlap[k];
          else observer.observe(*f);
          if (k>=24) overlap[k-24]=f->links;
        }
        frames.push_back(f);
      }
      const auto t = std::chrono::steady_clock::now();
      std::vector<Pose> direct;
      bool useImage = mode != "legacy" && mode != "model" && ImageMotion::propose(frames,direct);
      if (mode=="image" && !useImage) throw std::runtime_error("insufficient image evidence");
      auto source = mode=="legacy" ? MetricMotion::Source::Legacy :
                    useImage ? MetricMotion::Source::Image : MetricMotion::Source::Model;
      auto poses = motion.fit(useImage ? direct : input, frames, budget, source);
      const double ms =
          std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t).count();
      const auto timing = motion.timing();
      for (unsigned k = 0; k < count; ++k) {
        if (start + k < frozen.size()) {
          if (std::memcmp(poses[k].work.val, frozen[start + k].work.val, sizeof(cv::Matx33d)))
            throw std::runtime_error("later window rewrote frozen pose");
        } else
          frozen.push_back(poses[k]);
      }
      const unsigned paint = start + count == rows.size() ? count : 24;
      for (unsigned k = 0; k < paint; ++k) {
        const auto &r = rows.at(start + k);
        if (quality.accept(poses[k].work, frames[k]->match(), budget)) {
          failed = true;
          break;
        }
        std::vector<unsigned char> pixels(std::size_t(width) * height);
        read(filename(r, "source"), pixels.data(), pixels.size());
        if (!canvas.draw(cv::Mat(height, width, CV_8UC1, pixels.data()),
                         enlarge * poses[k].work * small, small, committed == 0))
          throw std::runtime_error("canvas denied");
        ++committed;
        if (r.value("source_kind", std::string()) == "thumbnail_expanded")
          ++expanded;
      }
      windows.push_back({{"start", start},
                         {"count", count},
                         {"paint", paint},
                         {"active", motion.active()},{"image",useImage},
                         {"features_ms", timing.featuresMs},
                         {"matching_ms", timing.matchingMs},
                         {"solving_ms", timing.solvingMs},
                         {"precision_ms", timing.precisionMs},
                         {"refined_observations", timing.refinedObservations},
                         {"iterations", timing.iterations},
                         {"elapsed_ms", ms}});
      if (start + count == rows.size())
        break;
    }
    Json trace = Json::array();
    for (auto pose : frozen)
      trace.push_back(
          {{"index", pose.index}, {"work", std::vector<double>(pose.work.val, pose.work.val + 9)}});
    std::ofstream(out + "-trace.json") << trace.dump(2) << '\n';
    auto b = canvas.bounds();
    Json report{{"frames", rows.size()},
                {"committed", committed},
                {"all_passed", committed == rows.size()},
                {"thumbnail_expanded_sources", expanded},
                {"windows", windows},
                {"bounds", {b.x, b.y, b.width, b.height}}};
    if (failed)
      report["failure"] = {{"index", committed},
                           {"kind", int(quality.diagnostic().failure)},
                           {"correlation", quality.diagnostic().correlation}};
    if (b.width && b.height) {
      std::ofstream f(out + ".pgm", std::ios::binary);
      f << "P5\n" << b.width << " " << b.height << "\n255\n";
      std::vector<unsigned char> pixels(b.width), mask(b.width);
      for (int y = 0; y < b.height; ++y) {
        if (canvas.row(y, pixels.data(), mask.data(), pixels.size()) != Code::Ok)
          throw std::runtime_error("canvas read failed");
        f.write(reinterpret_cast<char *>(pixels.data()), pixels.size());
      }
    }
    quality.clear();
    canvas.clear();
    motion.clear();
    overlap = {};
    report["released"] = budget->other == 0 && budget->canvas == 0 && budget->frameCount == 0;
    std::ofstream(out + ".json") << report.dump(2) << '\n';
    std::cout << report.dump() << '\n';
    return committed == rows.size() ? 0 : 1;
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 2;
  }
}
