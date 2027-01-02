#include "platform_inference.hpp"
#include "runtime_io.hpp"
#include "file_read.hpp"
#include <thread>

namespace penchat_scan {
#ifdef PENCHAT_SCAN_LEGACY_REPLAY
namespace {
// Only Engine's backend owner calls these methods. UI/capture never opts in.
class CompatibleRknn final : public pen::stream::Inference {
  std::unique_ptr<pen::stream::Inference> backend_;
  const bool sliced_;
  std::thread::id owner_;
public:
  CompatibleRknn(std::unique_ptr<pen::stream::Inference> backend, bool sliced)
      : backend_(std::move(backend)), sliced_(sliced) {}
  ~CompatibleRknn() override { close(); }
  void open() override {
    if (owner_==std::thread::id()) owner_=std::this_thread::get_id();
    if (owner_!=std::this_thread::get_id()) throw std::runtime_error("scan backend owner changed");
    RuntimeIoScope scope(sliced_); backend_->open();
  }
  void infer(const pen::stream::NetworkBatch &batch, pen::stream::Heads &heads) override {
    if (owner_!=std::this_thread::get_id()) throw std::runtime_error("scan inference outside backend owner");
    RuntimeIoScope scope(sliced_); backend_->infer(batch,heads);
  }
  void close() noexcept override {
    RuntimeIoScope scope(sliced_ && owner_==std::this_thread::get_id()); backend_->close();
  }
  size_t managedBytes() const noexcept override { return backend_->managedBytes(); }
  pen::stream::InferenceTiming timing() const noexcept override { return backend_->timing(); }
};
}
#endif
std::string scanRuntimePath(const CaptureProfile &p, const std::string &resources) {
  switch (p.inference.runtime) {
  case RuntimeKind::ImageOnly: return {};
#ifdef PENCHAT_SCAN_LEGACY_REPLAY
  case RuntimeKind::SystemRknn: return "librknnrt.so";
  case RuntimeKind::PrivateRknn:
    if (resources.empty() || resources.front()!='/')
      throw std::runtime_error("private scan runtime requires absolute resources");
    return resources+"/lib/"+p.inference.privateLibrary;
#else
  case RuntimeKind::PrivateRknn:
  case RuntimeKind::SystemRknn: break;
#endif
  case RuntimeKind::Cvi: break;
  }
  throw std::runtime_error("unsupported scan runtime");
}
std::unique_ptr<pen::stream::Inference> makePlatformInference(const CaptureProfile &p,
                                                            const std::string &resources) {
  validateProfile(p);
  const auto model=resources+"/"+p.inference.model, runtime=scanRuntimePath(p,resources);
#ifdef PENCHAT_CVI_CAPTURE
  // Legacy model comparisons live in the standalone replay target only.
  throw std::runtime_error("model inference unavailable in CPU scanner");
#else
  if (p.platform!=PlatformKind::Rockchip) throw std::runtime_error("CVI inference unavailable in RK executable");
#ifndef PENCHAT_SCAN_LEGACY_REPLAY
  throw std::runtime_error("RK model backend disabled");
#else
  // A copied policy alone must not enable the board-specific workaround.
  bool sliced=false;
  if (p.inference.compatibility==RuntimeCompatibility::Y02Dma091 && p.id=="y02-sc035gs") {
    const auto actual=scanProfile(readOptionalFile("/proc/device-tree/model"),
      readOptionalFile("/sys/class/video4linux/v4l-subdev2/name"));
    sliced=actual.id==p.id;
  }
  return std::unique_ptr<pen::stream::Inference>(new CompatibleRknn(pen::stream::makeRknn32(model,runtime),sliced));
#endif
#endif
}
} // namespace penchat_scan
