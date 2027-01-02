#pragma once
#include <opencv2/core.hpp>
#include <vector>

namespace pen::stream {
struct BinaryFeatures {
  std::vector<cv::Point2f> points;
  cv::Mat descriptors;
};
// At most 256 stable features from a bounded paper working image, never a
// retained sensor-frame copy. Extraction owns only transient scale-space data.
BinaryFeatures paperFeatures(const cv::Mat &gray);
std::vector<int> uniqueBinaryMatches(const BinaryFeatures &, const BinaryFeatures &);
// The same two-sided ratio/uniqueness rule, with each pair distance evaluated once.
std::vector<int> mutualBinaryMatches(const BinaryFeatures &, const BinaryFeatures &);
} // namespace pen::stream
