#include "png.hpp"
#include <cstdlib>
#include <fstream>
#include <png.h>
#include <stdexcept>
#include <unistd.h>
#include <vector>
using namespace penchat_scan;
namespace {
void require(bool okay, const char *reason) {
  if (!okay)
    throw std::runtime_error(reason);
}
} // namespace
int main() {
  char directory[] = "/tmp/penchat-png-XXXXXX";
  require(mkdtemp(directory), "temporary directory");
  const std::string small = std::string(directory) + "/small.png";
  const std::string large = std::string(directory) + "/large.png";
  try {
    for (const auto encoding : {PngEncoding::Standard, PngEncoding::Fast, PngEncoding::FastRle}) {
      writeGrayPng(small, 4, 3, [](int y, uint8_t *row) {
        for (int x = 0; x < 4; ++x)
          row[x] = uint8_t(y * 4 + x);
      }, nullptr, encoding);
      png_image image{};
      image.version = PNG_IMAGE_VERSION;
      require(png_image_begin_read_from_file(&image, small.c_str()),
              "decode PNG");
      image.format = PNG_FORMAT_GRAY;
      std::vector<uint8_t> decoded(PNG_IMAGE_SIZE(image));
      require(image.width == 4 && image.height == 3, "PNG dimensions");
      require(png_image_finish_read(&image, nullptr, decoded.data(), 0, nullptr),
              "decode pixels");
      png_image_free(&image);
      for (unsigned i = 0; i < decoded.size(); ++i)
        require(decoded[i] == i, "lossless grayscale rows");
      // Verify a full row predictor across zeros, runs and noisy ink, not only
      // the small monotonic fixture above.
      writeGrayPng(small, 513, 37, [](int y, uint8_t *row) {
        for (int x = 0; x < 513; ++x)
          row[x] = x < 128 ? 255 : x < 256 ? 0 : uint8_t((x * 31) ^ (y * 17));
      }, nullptr, encoding);
      image = {};
      image.version = PNG_IMAGE_VERSION;
      require(png_image_begin_read_from_file(&image, small.c_str()), "decode mixed PNG");
      image.format = PNG_FORMAT_GRAY;
      decoded.resize(PNG_IMAGE_SIZE(image));
      require(image.width == 513 && image.height == 37, "mixed PNG dimensions");
      require(png_image_finish_read(&image, nullptr, decoded.data(), 0, nullptr),
              "decode mixed pixels");
      png_image_free(&image);
      for (int y = 0; y < 37; ++y)
        for (int x = 0; x < 513; ++x)
          require(decoded[y * 513 + x] ==
                      (x < 128 ? 255 : x < 256 ? 0 : uint8_t((x * 31) ^ (y * 17))),
                  "lossless mixed rows");
      bool cancelled = false;
      try {
        writeGrayPng(large, 513, 37, [](int, uint8_t *) {
          throw std::runtime_error("cancelled row");
        }, nullptr, encoding);
      } catch (const std::runtime_error &) {
        cancelled = true;
      }
      require(cancelled && access(large.c_str(), F_OK) != 0 &&
                  access((large + ".part").c_str(), F_OK) != 0,
              "cancelled export cleanup");
    }
    uint32_t random = 123456789;
    bool limited = false;
    try {
      writeGrayPng(large, 4096, 4096, [&](int, uint8_t *row) {
        for (int x = 0; x < 4096; ++x) {
          random ^= random << 13;
          random ^= random >> 17;
          random ^= random << 5;
          row[x] = uint8_t(random);
        }
      }, nullptr, PngEncoding::FastRle);
    } catch (const PngSizeLimit &) {
      limited = true;
    }
    require(limited, "16MiB encoded limit");
    require(access(large.c_str(), F_OK) != 0 &&
                access((large + ".part").c_str(), F_OK) != 0,
            "failed export cleanup");
  } catch (...) {
    unlink(small.c_str());
    unlink(large.c_str());
    unlink((large + ".part").c_str());
    rmdir(directory);
    throw;
  }
  unlink(small.c_str());
  rmdir(directory);
}
