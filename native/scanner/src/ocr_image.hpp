#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <stdexcept>
#include <vector>
namespace penchat_scan {
// The OEM recognizer consumes 32-high lines. Retain 2x sampling margin for its
// final resize, without encoding a full-resolution photograph first. Complete
// canvas bounds are sampled; no source frames, line ends or text are trimmed.
struct OcrImage {
  int width = 0, height = 0;
  std::vector<uint8_t> pixels;
};
inline OcrImage ocrImage(int width, int height, size_t admission,
                         const std::function<void(int, uint8_t *)> &readRow) {
  if (width < 1 || height < 1 || width > 1024 * 1024)
    throw std::runtime_error("OCR image geometry");
  OcrImage out;
  out.height = std::min(64, height);
  out.width = std::max(1, int(std::lround(double(width) * out.height / height)));
  const uint64_t bytes = uint64_t(out.width) * out.height;
  const uint64_t scratch =
      out.height == height ? 0 : uint64_t(width) + uint64_t(out.width) * sizeof(uint64_t);
  if (bytes + scratch > admission || bytes > std::numeric_limits<size_t>::max())
    throw std::runtime_error("OCR image memory low");
  out.pixels.resize(size_t(bytes));
  if (out.height == height) {
    for (int y = 0; y < height; ++y)
      readRow(y, out.pixels.data() + size_t(y) * width);
    return out;
  }

  // Integrate pixel footprints in integer units of 1/out.width and
  // 1/out.height. A shared boundary row is read once. Even thin strokes
  // between sample centres contribute to the recognition raster.
  std::vector<uint8_t> row(width);
  std::vector<uint64_t> sums(out.width);
  const uint64_t area = uint64_t(width) * height;
  int loaded = -1;
  for (int y = 0; y < out.height; ++y) {
    std::fill(sums.begin(), sums.end(), 0);
    const int64_t bottom = int64_t(y + 1) * height;
    for (int64_t v = int64_t(y) * height; v < bottom;) {
      const int sy = int(v / out.height);
      const int64_t end = std::min(bottom, (int64_t(sy) + 1) * out.height);
      if (loaded != sy) {
        readRow(sy, row.data());
        loaded = sy;
      }
      for (int x = 0; x < out.width; ++x) {
        const int64_t right = int64_t(x + 1) * width;
        uint64_t line = 0;
        for (int64_t u = int64_t(x) * width; u < right;) {
          const int sx = int(u / out.width);
          const int64_t next = std::min(right, int64_t(sx + 1) * out.width);
          line += row[sx] * (next - u);
          u = next;
        }
        sums[x] += line * (end - v);
      }
      v = end;
    }
    for (int x = 0; x < out.width; ++x)
      out.pixels[size_t(y) * out.width + x] = uint8_t((sums[x] + area / 2) / area);
  }
  return out;
}
} // namespace penchat_scan
