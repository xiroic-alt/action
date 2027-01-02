#include "binary_features.hpp"
#include "precomp.hpp"
#include "kaze/AKAZEFeatures.h"
#include <cstdint>
#include <cstring>
#include <stdexcept>

namespace pen::stream {
namespace {
unsigned descriptorDistance(const uint8_t *left, const uint8_t *right) {
  unsigned cost = 0, k = 0;
  for (; k + 8 <= 61; k += 8) {
    uint64_t l, r;
    std::memcpy(&l, left + k, 8);
    std::memcpy(&r, right + k, 8);
    cost += __builtin_popcountll(l ^ r);
  }
  for (; k < 61; ++k)
    cost += __builtin_popcount(unsigned(left[k] ^ right[k]));
  return cost;
}
void validateDescriptors(const BinaryFeatures &a) {
  if (a.points.size() > 256 || a.descriptors.rows != int(a.points.size()) ||
      (!a.points.empty() && (a.descriptors.cols != 61 || a.descriptors.type() != CV_8UC1)))
    throw std::invalid_argument("paper_descriptor_match_contract");
}
struct Nearest {
  unsigned first = 1000, second = 1000;
  int index = -1;
  void add(unsigned cost, int at) {
    if (cost < first) {
      second = first;
      first = cost;
      index = at;
    } else if (cost < second)
      second = cost;
  }
  bool unique() const { return 10 * first < 7 * second; }
};
} // namespace
BinaryFeatures paperFeatures(const cv::Mat &gray) {
  if (gray.type() != CV_8UC1 || gray.cols < 2 || gray.rows < 2 || gray.total() > 180 * 324)
    throw std::invalid_argument("paper_feature_image_contract");
  cv::AKAZEOptions options;
  options.img_width = gray.cols;
  options.img_height = gray.rows;
  options.dthreshold = .0003f;
  // Two sublevels retain scale/rotation invariance without repeatedly building
  // near-duplicate diffusion levels. This never changes sensor/model frames.
  options.nsublevels = 2;
  cv::AKAZEFeatures extractor(options);
  extractor.Create_Nonlinear_Scale_Space(gray);
  std::vector<cv::KeyPoint> points;
  extractor.Feature_Detection(points);
  std::stable_sort(points.begin(), points.end(), [](const cv::KeyPoint &a, const cv::KeyPoint &b) {
    if (a.response != b.response)
      return a.response > b.response;
    if (a.pt.y != b.pt.y)
      return a.pt.y < b.pt.y;
    return a.pt.x < b.pt.x;
  });
  if (points.size() > 256)
    points.resize(256);
  BinaryFeatures result;
  if (!points.empty()) {
    extractor.Compute_Descriptors(points, result.descriptors);
    if (result.descriptors.type() != CV_8UC1 || result.descriptors.cols != 61 ||
        result.descriptors.rows != int(points.size()))
      throw std::runtime_error("paper_descriptor_contract");
    for (const auto &point : points)
      result.points.push_back(point.pt);
  }
  return result;
}

std::vector<int> uniqueBinaryMatches(const BinaryFeatures &a, const BinaryFeatures &b) {
  validateDescriptors(a);
  validateDescriptors(b);
  std::vector<int> result(a.points.size(), -1);
  if (a.descriptors.empty() || b.descriptors.rows < 2)
    return result;
  for (int i = 0; i < a.descriptors.rows; ++i) {
    const auto *left = a.descriptors.ptr<uint8_t>(i);
    unsigned first = 1000, second = 1000;
    int at = -1;
    for (int j = 0; j < b.descriptors.rows; ++j) {
      const auto *right = b.descriptors.ptr<uint8_t>(j);
      const unsigned cost = descriptorDistance(left, right);
      if (cost < first) {
        second = first;
        first = cost;
        at = j;
      } else if (cost < second)
        second = cost;
    }
    // Exact ties and repeated paper texture are ambiguous, including zero ties.
    if (10 * first < 7 * second)
      result[i] = at;
  }
  return result;
}
std::vector<int> mutualBinaryMatches(const BinaryFeatures &a, const BinaryFeatures &b) {
  validateDescriptors(a);
  validateDescriptors(b);
  std::vector<int> result(a.points.size(), -1);
  if (a.points.size() < 2 || b.points.size() < 2)
    return result;
  std::vector<Nearest> rows(a.points.size()), columns(b.points.size());
  for (unsigned i = 0; i < a.points.size(); ++i)
    for (unsigned j = 0; j < b.points.size(); ++j) {
      const auto cost =
          descriptorDistance(a.descriptors.ptr<uint8_t>(i), b.descriptors.ptr<uint8_t>(j));
      rows[i].add(cost, j);
      columns[j].add(cost, i);
    }
  for (unsigned i = 0; i < rows.size(); ++i)
    if (rows[i].unique()) {
      const auto &reverse = columns[rows[i].index];
      if (reverse.unique() && reverse.index == int(i))
        result[i] = rows[i].index;
    }
  return result;
}
} // namespace pen::stream
