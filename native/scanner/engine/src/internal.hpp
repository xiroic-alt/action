#pragma once
#include "geometry_decoder.hpp"
#include "pen_stream/dark_paper.hpp"
#include "pen_stream/stream.hpp"
#include <atomic>
#include <deque>
#include <condition_variable>
#include <climits>
#include <thread>
#include <limits>
#include <map>
#include <mutex>
#include <opencv2/core.hpp>
#include <sys/mman.h>
#include <unistd.h>

namespace pen::stream {
struct MemoryError : std::bad_alloc {
    const char *reason;
    explicit MemoryError(const char *r) : reason(r) {}
    const char *what() const noexcept override { return reason; }
};
struct Budget {
    Limits limits;
    std::recursive_mutex admission;
    std::atomic<std::size_t> frames{0}, canvas{0}, other{0};
    std::atomic<std::size_t> framePeak{0}, canvasPeak{0};
    std::atomic<unsigned> frameCount{0}, sessions{0};
    std::atomic<bool> loaded{false};
    std::atomic<std::size_t> available{0}, reserve{0};
    std::size_t ceiling = 0;
    std::chrono::steady_clock::time_point lastGood;
    bool hasSample = false;
    std::mutex monitorMutex;
    std::condition_variable monitorCv;
    bool monitorStopped = false;
    std::thread monitor;
    explicit Budget(Limits l) : limits(std::move(l)) {
        refresh();
        monitor = std::thread([this] {
            std::unique_lock<std::mutex> lock(monitorMutex);
            while (!monitorCv.wait_for(lock, std::chrono::milliseconds(100),
                                       [this] { return monitorStopped; })) {
                lock.unlock(); refresh(); lock.lock();
            }
        });
    }
    ~Budget() {
        { std::lock_guard<std::mutex> lock(monitorMutex); monitorStopped = true; }
        monitorCv.notify_all();
        if (monitor.joinable()) monitor.join();
    }
    std::size_t total() const { return frames + canvas + other; }
    void refresh() noexcept {
        try {
            // Serialize the sample with page allocation/free so allocations made
            // after a sample cannot all spend the same unreserved headroom.
            std::lock_guard<std::recursive_mutex> lock(admission);
            const auto m = limits.memoryProbe ? limits.memoryProbe() : systemMemory();
            if (!m.valid || !m.total || m.available > m.total) return;
            available = m.available;
            reserve = std::max(std::size_t(32 * MiB), m.total / 20);
            const auto headroom = m.available > reserve ? m.available - reserve : 0;
            ceiling = total() + headroom;
            hasSample = true; lastGood = std::chrono::steady_clock::now();
        } catch (...) { /* A failed sample expires, never grants more memory. */ }
    }
    const char *reason(std::size_t extra = 0) {
        std::lock_guard<std::recursive_mutex> lock(admission);
        if (!hasSample || std::chrono::steady_clock::now() - lastGood >= std::chrono::seconds(1))
            return "system_memory_unavailable";
        if (available <= reserve || total() > ceiling || extra > ceiling - total())
            return "system_memory_low";
        return "";
    }
    void require(std::size_t extra) {
        const auto why = reason(extra);
        if (*why) throw MemoryError(why);
    }
    void peak() {
        framePeak.store(std::max(framePeak.load(), frames.load()));
        canvasPeak.store(std::max(canvasPeak.load(), canvas.load()));
    }
};
class Pages {
    void *data_ = nullptr;
    std::size_t n_ = 0;
    std::shared_ptr<Budget> budget_;
    std::atomic<std::size_t> *category_ = nullptr;

  public:
    Pages() = default;
    Pages(const Pages &) = delete;
    Pages &operator=(const Pages &) = delete;
    ~Pages() {
        clear();
    }
    void clear() {
        if (data_) {
            std::lock_guard<std::recursive_mutex> guard(budget_->admission);
            munmap(data_, n_);
            *category_ -= n_;
        }
        data_ = nullptr;
        n_ = 0;
    }
    void allocate(std::size_t n, const std::shared_ptr<Budget> &b, std::atomic<std::size_t> &c) {
        std::lock_guard<std::recursive_mutex> guard(b->admission);
        if (!n || n > std::numeric_limits<std::size_t>::max() - 4095)
            throw MemoryError("memory_allocation_failed");
        n = (n + 4095) & ~std::size_t(4095);
        b->require(n);
        if (b->limits.allocationProbe && !b->limits.allocationProbe(n))
            throw MemoryError("memory_allocation_failed");
        void *p = mmap(nullptr, n, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p == MAP_FAILED)
            throw MemoryError("memory_allocation_failed");
        clear();
        data_ = p;
        n_ = n;
        budget_ = b;
        category_ = &c;
        c += n;
        b->peak();
    }
    std::uint8_t *bytes() {
        return static_cast<std::uint8_t *>(data_);
    }
    const std::uint8_t *bytes() const {
        return static_cast<const std::uint8_t *>(data_);
    }
    std::size_t size() const {
        return n_;
    }
};
// The tracker always works on an upright 80-column grid. Only the
// sampling transform, aperture and illumination depend on the optics.
struct PaperSpace {
    bool full, rotated, upright;
    PaperSpace(bool field, Rotation rotation, bool paper)
        : full(field), rotated(rotation == Rotation::CounterClockwise90),
          upright(!field && (paper || rotated)) {}
    explicit PaperSpace(const Config &c) : PaperSpace(c.fullField(), c.rotation, c.uprightPaper) {}
    bool contact() const { return upright && !rotated; }
    int rows() const { return full ? 60 : 144; }
};
struct PaperLinks;
class ImageMotion;
struct Frame {
    std::shared_ptr<const PaperLinks> links;
    std::shared_ptr<Budget> budget;
    Pages storage, model, paperFeatures;
    cv::Rect modelField;
    Rotation rotation = Rotation::None;
    cv::Point2d grainStep{};
    cv::Point coarseShift;
    bool hasCoarseShift = false;
    bool wholePaper = false;
    bool fullField() const { return wholePaper || !modelField.empty(); }
    int thumbnailHeight() const { return fullField() ? 60 : 144; }
    cv::Mat raw() { return cv::Mat(height, width, CV_8UC1, y()); }
    cv::Mat thumbnail() { return cv::Mat(thumbnailHeight(), 80, CV_8UC1, match()); }
    cv::Mat detail();
    unsigned paperFeatureCount = 0;
    bool paperFeaturesReady = false;
    int width = 0, height = 0;
    std::uint64_t sequence = 0, index = std::uint64_t(-1);
    std::int64_t timestamp = 0;
    float brightness = 1;
    penchat_scan::DarkPaperTone darkPaper;
    ~Frame() {
        if (budget)
            --budget->frameCount;
    }
    std::uint8_t *y() {
        return storage.bytes();
    }
    std::uint8_t *match() {
        return model.bytes();
    }
};
using FramePtr = std::shared_ptr<Frame>;
std::pair<std::size_t, std::size_t> rss(std::size_t *swap = nullptr);
void resizeCamera(const cv::Mat &, cv::Mat &, int, int);
void resizeCameraTone(const cv::Mat &, cv::Mat &, int, int,const std::uint8_t *lookup);
cv::Mat rotateY(const cv::Mat &, Rotation);
// Independently specified pixel-center mapping; raw sensor -> model work coords.
cv::Matx33d rawToWork(int width, int height, Rotation, int workWidth = 160, int workHeight = 288);
void contactBlur(const cv::Mat &, cv::Mat &);
void contactScores(const cv::Mat &image, const cv::Mat &patch, cv::Mat &scores, int step = 4);
bool emptyPaperEndpoint(const cv::Mat &raw);
bool darkUnprintedEdge(const cv::Mat &raw);
struct Selection {
    cv::Mat previous, contactSample;
    bool motionEligible_ = false, motionTail_ = false;
    uint64_t lastSelectedSequence_ = 0;
    double recentTravel_ = 0;
    bool accept(const cv::Mat &upright);
    bool acceptMotion(const cv::Mat &upright, penchat_scan::DarkPaperTone *tone = nullptr,
                      const penchat_scan::DarkPaperTone *last = nullptr, Frame *field = nullptr,
                      const cv::Mat &reduced = {}, const ImageMotion *motion = nullptr,
                      Frame *frame = nullptr, bool contact = false);
    bool duplicate = false;
    bool motionEligible() const { return motionEligible_; }
    bool motionTail() const { return motionTail_; }
    static double texture(const cv::Mat &small);
};
struct Pose {
    std::uint64_t index;
    cv::Matx33d work;
};
class WindowGeometry {
    std::array<y07::DecodedFrame, 32> previous_{};
    std::uint64_t previousStart_ = 0, next_ = 0;
    bool hasPrevious_ = false;
    int carryX_ = 0, carryY_ = 0, carryScale_ = 0;

  public:
    std::vector<Pose> consume(std::uint64_t start, const std::vector<y07::DecodedFrame> &,
                              unsigned valid, bool last);
    std::vector<Pose> flush();
    std::vector<Pose> pending() const;
    static cv::Matx33d construct(const y07::DecodedFrame &, float x, float y, float scale);
};
// Validate before painting: a plausible finite homography can still fold or
// misalign a lifted/turning tail over already committed text. Only small model
// images are retained; no source-frame ownership or model output is changed.
bool refineImageTransform(const std::uint8_t *, const std::uint8_t *, const cv::Matx33d &,
                          cv::Matx33d &, const std::shared_ptr<Budget> &, Pages &);
class GeometryQuality {
    static constexpr unsigned History = 8;
    int rows_ = 144;
    Pages images_;
    std::array<cv::Matx33d, History> poses_;
    unsigned used_ = 0, next_ = 0;
    GeometryDiagnostic diagnostic_;
    Pages refinementScratch_;
    cv::Point2d paperOffset_{};
    cv::Matx33d lastModel_ = cv::Matx33d::eye();
    bool hasModel_ = false, checkTranslation_ = false;
    const char *validate(const cv::Matx33d &, const std::uint8_t *, double ruleTravel = 0);

  public:
    void verifyTranslation(bool enabled) { checkTranslation_ = enabled; }
    void fullField(bool full) {
        int rows = full ? 60 : 144;
        if (rows_ != rows && images_.size())
            throw std::logic_error("geometry_history_shape");
        rows_ = rows;
    }
    const char *accept(const cv::Matx33d &, const std::uint8_t *, const std::shared_ptr<Budget> &,
                       double ruleTravel = 0);
    cv::Matx33d alignRule(const cv::Matx33d &, const uint8_t *, double travel);
    GeometryDiagnostic diagnostic() const { return diagnostic_; }
    cv::Matx33d refine(const cv::Matx33d &, const std::uint8_t *, const std::shared_ptr<Budget> &, bool &);
    void rememberModel(const cv::Matx33d &model) { lastModel_ = model; hasModel_ = true; }
    void finish() { refinementScratch_.clear(); }
    void clear() { images_.clear(); finish(); used_ = next_ = 0; hasModel_ = false; paperOffset_ = {}; }
};
// Coarse illumination in sensor coordinates. Included in the per-result
// budget, independent of scan length. The final bin is split at the rim.
using PaperLightGrid = std::array<std::array<float, 25>, 16>;
struct PaperLightHistory {
    PaperLightGrid white{};
    float falloff = 0, level = 0;
    bool active = false;
};
class MemoryCanvas {
    static constexpr int T = 128, N = T * T;
    struct Tile {
        std::shared_ptr<Budget> budget;
        Pages hot, cold;
        std::size_t coldSize = 0;
        std::uint64_t age = 0;
        bool pinned = false;
        explicit Tile(std::shared_ptr<Budget> b) : budget(std::move(b)) {
            std::lock_guard<std::recursive_mutex> guard(budget->admission);
            budget->require(256);
            budget->canvas += 256;
        }
        ~Tile() {
            std::lock_guard<std::recursive_mutex> guard(budget->admission);
            budget->canvas -= 256;
        }
    };
    std::shared_ptr<Budget> budget_;
    std::map<std::pair<int, int>, std::unique_ptr<Tile>> tiles_;
    std::uint64_t clock_ = 0;
    Bounds bounds_{};
    PaperLightHistory paperHistory_;
    uint64_t suspectSeams_ = 0;
    std::array<std::array<float, 8>, 8> shadeHistory_{};
    struct Border {
        int start = INT_MAX, safe = INT_MAX, inset = INT_MAX;
        uint8_t low = 255, high = 0, count = 0;
    };
    struct Column {
        Border top, bottom;
    };
    Pages edges_;
    bool visible(int x, int y) const {
        if (!edges_.size())
            return true;
        const auto &c = reinterpret_cast<const Column *>(edges_.bytes())[x - bounds_.x];
        return y >= c.top.inset && -y >= c.bottom.inset;
    }
    alignas(float) std::array<std::uint8_t, N * 7 + T * sizeof(std::uint32_t)> scratch_{};
    bool compress(Tile &);
    bool room(std::size_t);
    bool heat(Tile &);
    static int divide(int x) {
        return x >= 0 ? x / T : (x + 1) / T - 1;
    }

  public:
    explicit MemoryCanvas(std::shared_ptr<Budget> b) : budget_(std::move(b)) {}
    bool draw(const cv::Mat &gray, const cv::Matx33d &rawToCanvas, const cv::Matx33d &rawToSmall,
              bool first, const penchat_scan::DarkPaperTone *underlayTone = nullptr,
              bool preserveOverlap = false, bool brightenPaper = false, bool linearEdgeLight = false,
              bool nativeUnderlay = false, bool compensateShade = false, bool enhancePrint = false);
    uint64_t suspectSeams() const { return suspectSeams_; }
    void resetLighting() { paperHistory_ = {}; shadeHistory_ = {}; }
    Bounds bounds() const {
        return bounds_;
    }
    void clear() {
        tiles_.clear();
        suspectSeams_ = 0;
        bounds_ = {};
        paperHistory_ = {};
        shadeHistory_ = {};
        edges_.clear();
    }
    void finishEdges() noexcept;
    void compact() noexcept;
    Code preview(int, int, std::uint8_t *, std::uint8_t *, std::size_t);
    Code row(int, std::uint8_t *, std::uint8_t *, std::size_t);
};
} // namespace pen::stream
