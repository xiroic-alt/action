#include "png.hpp"
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <chrono>
#include <fcntl.h>
#include <png.h>
#include <stdexcept>
#include <unistd.h>
#include <vector>
#include <zlib.h>
namespace penchat_scan {
namespace {
struct Output {
  int fd;
  size_t bytes;
  volatile bool *limited;
};
void output(png_structp png, png_bytep bytes, png_size_t count) {
  auto &o = *static_cast<Output *>(png_get_io_ptr(png));
  if (count > 16 * 1024 * 1024 - o.bytes) {
    *o.limited = true;
    png_error(png, "PNG exceeds 16 MiB");
  }
  while (count) {
    auto n = ::write(o.fd, bytes, count);
    if (n < 0 && errno == EINTR)
      continue;
    if (n <= 0)
      png_error(png, "PNG write failed");
    bytes += n;
    count -= size_t(n);
    o.bytes += size_t(n);
  }
}
} // namespace
void writeGrayPng(const std::string &path, int w, int h,
                  const std::function<void(int, uint8_t *)> &row,
                  PngTiming *timing, PngEncoding encoding) {
  const auto now=[] {return uint64_t(std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());};
  if(timing)*timing={};
  if (w < 1 || h < 1 || w > 1024 * 1024)
    throw std::runtime_error("unsupported scan image dimensions");
  auto part = path + ".part";
  int fd = open(part.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
  if (fd < 0)
    throw std::runtime_error("cannot create scan image");
  auto png =
      png_create_write_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
  auto info = png ? png_create_info_struct(png) : nullptr;
  volatile bool limited = false;
  Output out{fd, 0, &limited};
  std::vector<uint8_t> pixels(w);
  bool okay = false;
  if (png && info && !setjmp(png_jmpbuf(png))) {
    png_set_write_fn(png, &out, output, nullptr);
    if (encoding != PngEncoding::Standard) {
      // Choose one cheap predictor instead of scoring every filter per row.
      png_set_filter(png, PNG_FILTER_TYPE_BASE, PNG_FILTER_SUB);
      png_set_compression_level(png, 1);
      if (encoding == PngEncoding::FastRle)
        png_set_compression_strategy(png, Z_RLE);
    }
    png_set_IHDR(png, info, w, h, 8, PNG_COLOR_TYPE_GRAY, PNG_INTERLACE_NONE,
                 PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);
    const auto started=now();
    for (int y = 0; y < h; ++y) {
      bool read = true;
      try {
        row(y, pixels.data());
      } catch (...) {
        read = false;
      }
      if (!read)
        png_error(png, "scan row unavailable");
      png_write_row(png, pixels.data());
    }
    const auto rowsDone=now();
    png_write_end(png, info);
    if(timing){timing->rowsUs=rowsDone-started;timing->finishUs=now()-rowsDone;}
    okay = true;
  }
  if (png)
    png_destroy_write_struct(&png, info ? &info : nullptr);
  const auto syncStart=now();
  if (okay && fsync(fd))okay=false;
  if(timing)timing->syncUs=now()-syncStart;
  if (close(fd))
    okay = false;
  if (okay && rename(part.c_str(), path.c_str()))
    okay = false;
  if (!okay) {
    unlink(part.c_str());
    if (limited) throw PngSizeLimit();
    throw std::runtime_error("scan PNG failed");
  }
}
bool readGrayPng(const std::string &path, int &width, int &height,
                 std::vector<std::uint8_t> &pixels) {
  png_image image;
  std::memset(&image, 0, sizeof(image));
  image.version = PNG_IMAGE_VERSION;
  if (!png_image_begin_read_from_file(&image, path.c_str())) {
    std::fprintf(stderr, "SCAN_READ_PNG begin failed: %s\n", image.message);
    return false;
  }
  image.format = PNG_FORMAT_GRAY;
  const size_t bytes = PNG_IMAGE_SIZE(image);
  if (bytes == 0 || bytes > 64u * 1024u * 1024u) {
    png_image_free(&image);
    return false;
  }
  std::vector<std::uint8_t> buffer(bytes);
  if (!png_image_finish_read(&image, nullptr, buffer.data(), 0, nullptr)) {
    std::fprintf(stderr, "SCAN_READ_PNG finish failed: %s\n", image.message);
    png_image_free(&image);
    return false;
  }
  width = int(image.width);
  height = int(image.height);
  pixels.swap(buffer);
  png_image_free(&image);
  return width > 0 && height > 0;
}

} // namespace penchat_scan
