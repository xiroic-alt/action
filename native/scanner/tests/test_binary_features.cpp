#include "binary_features.hpp"
#include <cmath>
#include <iostream>
#include <opencv2/imgproc.hpp>
#include <stdexcept>
using namespace pen::stream;
static void need(bool value, const char *reason) {
  if (!value)
    throw std::runtime_error(reason);
}
int main() {
  cv::Mat page(324, 180, CV_8UC1);
  cv::RNG noise(123503);
  noise.fill(page, cv::RNG::UNIFORM, 175, 220);
  cv::GaussianBlur(page, page, {3, 3}, 0);
  cv::rectangle(page, {4, 45, 172, 60}, cv::Scalar(25), -1);
  cv::putText(page, "ASSEMBLY", {8, 82}, cv::FONT_HERSHEY_SIMPLEX, .6, cv::Scalar(240), 2);
  cv::rectangle(page, {16, 170, 140, 105}, cv::Scalar(35), 3);
  const double angle = .045, scale = 1.035;
  cv::Matx33d h(scale * cos(angle), -scale * sin(angle), 7, scale * sin(angle), scale * cos(angle),
                -11, .0001, -.00008, 1);
  cv::Mat moving;
  cv::warpPerspective(page, moving, h, page.size(), cv::INTER_LINEAR, cv::BORDER_CONSTANT,
                      cv::Scalar(210));
  moving.convertTo(moving, CV_8U, .9, 15);
  const auto a = paperFeatures(page), b = paperFeatures(moving);
  need(a.points.size() <= 256 && b.points.size() <= 256, "feature bound");
  auto forward = uniqueBinaryMatches(a, b), reverse = uniqueBinaryMatches(b, a);
  unsigned found = 0, correct = 0;
  double sum = 0;
  for (unsigned i = 0; i < forward.size(); ++i)
    if (forward[i] >= 0 && reverse[forward[i]] == int(i)) {
      ++found;
      const auto p = a.points[i];
      const auto q = h * cv::Vec3d(p.x, p.y, 1);
      const double error = cv::norm(b.points[forward[i]] - cv::Point2f(q[0] / q[2], q[1] / q[2]));
      if (error < 2) {
        ++correct;
        sum += error;
      }
    }
  need(correct >= 12 && correct * 100 >= found * 90, "known image transform matches");
  need(sum / correct < 1, "descriptor geometric precision");
  need(paperFeatures(cv::Mat(324, 180, CV_8UC1, cv::Scalar(210))).points.empty(),
       "blank paper has no invented evidence");
  BinaryFeatures repeated;
  repeated.points = {{10, 10}, {20, 20}};
  repeated.descriptors = cv::Mat::zeros(2, 61, CV_8UC1);
  const auto ties = uniqueBinaryMatches(repeated, repeated);
  need(ties.size() == 2 && ties[0] == -1 && ties[1] == -1, "ambiguous duplicate descriptors");
  for (unsigned count : {0u, 1u, 2u, 7u, 33u, 256u}) {
    BinaryFeatures left, right;
    left.points.resize(count);
    right.points.resize(count ? count + (count < 256) : 0);
    if (count) {
      left.descriptors.create(count, 61, CV_8UC1);
      right.descriptors.create(right.points.size(), 61, CV_8UC1);
      noise.fill(left.descriptors, cv::RNG::UNIFORM, 0, 256);
      noise.fill(right.descriptors, cv::RNG::UNIFORM, 0, 256);
      for (unsigned i = 0; i < count; ++i)
        left.descriptors.row(i).copyTo(right.descriptors.row(i));
      if (count > 2)
        right.descriptors.row(0).copyTo(right.descriptors.row(1));
    }
    const auto forward = uniqueBinaryMatches(left, right),
               reverse = uniqueBinaryMatches(right, left);
    const auto mutual = mutualBinaryMatches(left, right);
    need(mutual.size() == forward.size(), "single-pass match result size");
    for (unsigned i = 0; i < forward.size(); ++i) {
      const int expected = forward[i] >= 0 && reverse[forward[i]] == int(i) ? forward[i] : -1;
      need(mutual[i] == expected, "single-pass mutual rule must preserve two-pass result");
    }
  }
  bool invalid = false;
  try {
    paperFeatures(cv::Mat(600, 600, CV_8UC1));
  } catch (const std::invalid_argument &) {
    invalid = true;
  }
  need(invalid, "bounded scale-space workspace");
  std::cout << "binary_mutual=" << found << " correct=" << correct
            << " mean_error=" << sum / correct << '\n';
}
