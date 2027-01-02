#pragma once
#include "internal.hpp"
namespace pen::stream {
// Scan-local common paper projection and image-supported paper motion. A window
// never rewrites earlier poses: its first eight are frozen overlap anchors.
class MetricMotion {
  struct Impl;
  std::unique_ptr<Impl> impl_;

public:
  struct Preparation {
    std::uint64_t elapsedUs = 0;
    unsigned frames = 0;
  };
  // No solver state or NPU access. The Engine serializes preparation across
  // windows; completed compact features stay on their existing frame owners.
  static Preparation prepare(const std::vector<FramePtr> &, const std::shared_ptr<Budget> &,
                             const std::atomic<bool> *cancelled = nullptr);
  struct Timing {
    double featuresMs = 0, matchingMs = 0, solvingMs = 0, precisionMs = 0;
    unsigned pointEdges = 0, lineEdges = 0, iterations = 0, refinedObservations = 0;
  };
  MetricMotion();
  ~MetricMotion();
  enum class Source { Legacy, Image, Model };
  std::vector<Pose> fit(const std::vector<Pose> &, const std::vector<FramePtr> &,
                        const std::shared_ptr<Budget> &, Source = Source::Legacy,
                        bool uprightPaper = false, bool restart = false);
  std::vector<Pose> tail() const;
  bool active() const;
  Timing timing() const;
  void clear();
};
} // namespace pen::stream
