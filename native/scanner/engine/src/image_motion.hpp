#pragma once
#include "internal.hpp"

namespace pen::stream {
// Preprocessor-owned, two detail and two coarse views. Observations attached to a
// frame are immutable by the time the frame reaches the prepared queue.
struct PaperLink {
  cv::Matx33d local;
  bool scaleChange() const;
  cv::Matx33d rigidStep(int height) const;
  struct Match {
    cv::Point2f from, to;
  };
  std::array<Match, 24> matches{};
  unsigned count = 0;
  bool translation = false;
};
struct PaperLinks {
  explicit PaperLinks(const std::shared_ptr<Budget> &b) : budget(b) {
    std::lock_guard<std::recursive_mutex> lock(budget->admission);
    budget->require(sizeof(PaperLinks));
    budget->other += sizeof(PaperLinks);
  }
  PaperLinks(const PaperLinks &) = delete;
  ~PaperLinks() { budget->other -= sizeof(PaperLinks); }
  const std::shared_ptr<Budget> budget;
  PaperLink adjacent, skip;
  cv::Point2d gapStep{};
  double gapUs = 0;
  bool overlapChecked = false;
  bool estimated = false;
  double ruleTravel = 0; // Horizontal shift in thumbnail coordinates.
  bool contactSpanPending = false, deferredContactSpan = false, reflection = false;
  bool ambiguous = false, wideRecovered = false, texture = false, textureSpan = false;
};

// Full-density normalized correlation for bounded high-pass texture tiles.
void textureScores(const cv::Mat &field, const cv::Mat &tile, cv::Mat &scores);
// Whole-field coarse displacement, in 80 x 60 thumbnail pixels.
bool paperShift(const cv::Mat &now, const cv::Mat &before, cv::Point &shift);
// Accept scale changes only when several independent regions agree.
bool supportsUprightStep(const uint8_t *now, const uint8_t *last, const cv::Matx33d &step,
                         bool fastSeed = false);

class ImageMotion {
  cv::Mat last_, older_, lastCoarse_, olderCoarse_;
  cv::Mat lastPaper_, olderPaper_, lastSweep_;
  bool overlapVerified_ = false;
  cv::Point2d velocity_{};
  int64_t previousTime_ = 0;
  uint64_t previousSequence_ = 0;
  cv::Point2d lastRate_{};
  bool stable_ = false, gapPending_ = false;
  double contactSlope_ = 0;
  double ruleTravel_ = 0; // Distance since the last two-dimensional observation.
  unsigned contactLifts_ = 0;
  bool previousGood_ = false, previousTexture_ = false, previousFibre_ = false;
  cv::Matx33d prior_ = cv::Matx33d::eye();
  std::uint64_t next_ = 0;

public:
  bool steadyContact(const Frame &frame) const {
    const double dt = double(frame.timestamp) - previousTime_;
    const auto d = lastRate_ * dt;
    return previousGood_ && stable_ && !previousTexture_ && dt > 0 && dt <= 18000 &&
           d.x > 6.5 && d.x < 9 && std::abs(d.y) < 1.6;
  }
  bool grain(Frame &, const cv::Mat &) const;
  void observe(Frame &, bool uprightPaper = false, const cv::Mat *selectedBlur = nullptr);
  static bool recheckStart(Frame &, Frame &, Frame &);
  static bool anchoredSpan(const PaperLinks &, const PaperLinks &);
  static bool finishGap(const std::vector<FramePtr> &);
  static bool recoverField(const cv::Mat &now, const cv::Mat &last, const cv::Mat &older,
                           const cv::Matx33d &prior, cv::Point2d travel, PaperLink &adjacent, PaperLink &skip);
  static bool measureFibres(const cv::Mat &now, const cv::Mat &before, PaperLink &link);
  static bool measureTable(const cv::Mat &now, const cv::Mat &before, PaperLink &link);
  static bool measureSpan(const cv::Mat &now, const cv::Mat &before, const cv::Matx33d &prediction,
                          PaperLink &link);
  enum class Fallback { MissingLink, Conflict, Sparse };
  // Local to one window, shared only by its full, suffix and prefix checks.
  // Slots are keyed by the final frame of each two-step interval.
  struct RuleFit {
    cv::Matx33d first, second;
  };
  struct SpanChecks {
    // Populated only for a remeasured conflict (evidence == 2).
    std::array<RuleFit, 32> ruleFits;
    std::array<int8_t, 32> evidence{};
  };
  static bool propose(const std::vector<FramePtr> &, std::vector<Pose> &, Fallback *reason = nullptr,
                      SpanChecks *checks = nullptr);
  static std::vector<Pose> localModel(const std::vector<y07::DecodedFrame> &, unsigned valid,
                                      std::uint64_t start, const Frame &frame);
};
} // namespace pen::stream
