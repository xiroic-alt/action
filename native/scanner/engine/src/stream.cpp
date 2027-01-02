#include "internal.hpp"
#include "metric_motion.hpp"
#include "image_motion.hpp"
#include "photo_cpu.hpp"
#include <cmath>
#include <condition_variable>
#include <cstring>
#include <future>
#include <opencv2/core/ocl.hpp>
#include <opencv2/imgproc.hpp>
#include <stdexcept>
#include <thread>
#if defined(__GLIBC__)
#include <malloc.h>
#endif

namespace pen::stream {
// At review time only. A dark low-detail surface with a broad light
// boundary is a clue about lift-off, never permission to discard a frame.
bool darkUnprintedEdge(const cv::Mat &raw) {
    if (raw.cols < 32 || raw.rows < 32 || raw.type() != CV_8U)
        return false;
    uint8_t cells[32][32];
    int dark = 0, bright = 0, low = 255, high = 0;
    for (int j = 0; j < 32; ++j) {
        for (int i = 0; i < 32; ++i) {
            int sum = 0, samples = 0;
            for (int y = j * raw.rows / 32; y < (j + 1) * raw.rows / 32; ++y)
                for (int x = i * raw.cols / 32; x < (i + 1) * raw.cols / 32; ++x) {
                    sum += raw.ptr<uint8_t>(y)[x];
                    ++samples;
                }
            const int v = sum / samples;
            cells[j][i] = v;
            dark += v < 95;
            bright += v >= 155;
            low = std::min(low, v);
            high = std::max(high, v);
        }
    }
    if (dark < 512 || high - low < 55 || (dark < 960 && bright < 96))
        return false;
    int strokes = 0;
    for (int i = 0; i < 32; ++i)
        for (int j = 1; j < 31; ++j) {
            strokes += std::min(cells[i][j-1], cells[i][j+1]) - cells[i][j] > 19;
            strokes += std::min(cells[j-1][i], cells[j+1][i]) - cells[j][i] > 19;
            if (strokes > 5)
                return false;
        }
    return true;
}

struct Result::Impl {
    mutable std::mutex mutex, canvasMutex;
    std::shared_ptr<Budget> budget;
    ScanId scan = 0;
    std::size_t reservation = 0;
    Config config;
    Pages rawGain;
    MemoryCanvas canvas;
    std::vector<FramePtr> unlocated;
    Counts count;
    Status state = Status::Processing;
    std::string failure;
    GeometryDiagnostic geometryDiagnostic;
    explicit Impl(std::shared_ptr<Budget> b) : budget(b), canvas(std::move(b)) {
        ++budget->sessions;
    }
    ~Impl() {
        std::vector<FramePtr>().swap(unlocated);
        rawGain.clear();
        canvas.clear();
        config.calibration.reset();
        budget->other -= reservation;
        --budget->sessions;
    }
};
Result::Result(std::shared_ptr<Impl> p) : p_(std::move(p)) {}
Result::~Result() = default;
ScanId Result::scanId() const {
    return p_->scan;
}
Status Result::status() const {
    std::lock_guard<std::mutex> l(p_->mutex);
    return p_->state;
}
Counts Result::counts() const {
    std::lock_guard<std::mutex> l(p_->mutex);
    auto c = p_->count;
    // Only count contiguous edges. A gap inside the page is never a tail.
    if (c.committed && c.unlocated && c.committed + c.unlocated == c.selected) {
        for (const auto &f : p_->unlocated) {
            if (f->index != c.unlocatedStart) break;
            ++c.unlocatedStart;
        }
        for (auto it = p_->unlocated.rbegin(); it != p_->unlocated.rend(); ++it) {
            if ((*it)->index != c.selected - 1 - c.unlocatedEnd) break;
            ++c.unlocatedEnd;
        }
    }
    c.pending = c.received - c.filtered - c.committed - c.unlocated;
    return c;
}
Bounds Result::bounds() const {
    std::lock_guard<std::mutex> l(p_->canvasMutex);
    return p_->canvas.bounds();
}
std::string Result::reason() const {
    std::lock_guard<std::mutex> l(p_->mutex);
    return p_->failure;
}
GeometryDiagnostic Result::geometryDiagnostic() const {
    std::lock_guard<std::mutex> l(p_->mutex);
    return p_->geometryDiagnostic;
}
Code Result::readRow(int y, std::uint8_t *g, std::uint8_t *m, std::size_t n) const {
    std::lock_guard<std::mutex> l(p_->canvasMutex);
    return p_->canvas.row(y, g, m, n);
}
Code Result::readPreview(int w, int h, std::uint8_t *g, std::uint8_t *m, std::size_t n) const {
    const auto started=std::chrono::steady_clock::now();
    Code result;
    {
        std::lock_guard<std::mutex> l(p_->canvasMutex);
        result=p_->canvas.preview(w,h,g,m,n);
    }
    const auto elapsed=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-started).count();
    {
        std::lock_guard<std::mutex> lock(p_->mutex);
        ++p_->count.previewReads;p_->count.previewUs+=elapsed;
    }
    return result;
}
std::size_t Result::unlocatedCount() const {
    std::lock_guard<std::mutex> l(p_->mutex);
    return p_->unlocated.size();
}
RawFrameView Result::unlocatedFrame(std::size_t i) const {
    std::lock_guard<std::mutex> l(p_->mutex);
    if (i >= p_->unlocated.size())
        return {};
    auto &f = *p_->unlocated[i];
    return {f.y(), f.width, f.height, f.width, f.sequence, f.timestamp};
}

// Diagnose an already failed match, never remove a frame based on
// exposure. A specular reflection occupies a small part of a dark field.
static bool sparseReflection(const std::vector<FramePtr> &frames, size_t start) {
    unsigned consecutive = 0;
    for (size_t k = start; k < frames.size(); ++k) {
        const auto &f = frames[k];
        if (!f->fullField() || !f->storage.size())
            return false;
        const auto raw = f->raw();
        unsigned dark = 0, clipped = 0, samples = 0;
        // Exclude the lamp rail and the outer housing.
        for (int y = raw.rows / 6; y < raw.rows * 5 / 6; y += 4) {
            const auto *row = raw.ptr<uint8_t>(y);
            for (int x = raw.cols / 3; x < raw.cols * 9 / 10; x += 4) {
                dark += row[x] < 40;
                clipped += row[x] > 175;
                ++samples;
            }
        }
        consecutive = dark * 2 > samples && clipped >= 5 && clipped * 20 < samples
                          ? consecutive + 1 : 0;
        if (consecutive >= 3)
            return true;
    }
    return false;
}

struct Engine::Impl {
    struct Scan {
        ScanId id = 0;
        Callbacks cb;
        std::shared_ptr<Result::Impl> result;
        std::deque<FramePtr> raw, prepared, window;
        FramePtr first;
        // Preprocessor-only owners, released in sequence before windowing.
        std::vector<FramePtr> gap;
        int64_t firstSourceTime = 0;
        Selection selector;
        ImageMotion motion;
        penchat_scan::DarkPaperTone lastDarkPaper;
        WindowGeometry geometry;
        GeometryQuality quality;
        MetricMotion metric;
        bool neutralGain = false;
        bool sealed = false, preprocessed = false, npuSealed = false, capacity = false, haveBatch = false;
        std::atomic<bool> broken{false}, cancelled{false};
        const char *pendingStop = nullptr;
        const char *capacityReason = nullptr;
        const char *localizationStop = nullptr;
        // Only the render thread advances these. Source identities are
        // global to the stroke, but each verified piece has its own pose.
        const char *firstBreak = nullptr;
        uint64_t nextPaint = 0;
        double offsetX = 0, offsetY = 0;
        double leftLimit = 0;
        std::uint64_t seen = 0, selected = 0, start = 0;
    };
    struct Job {
        std::shared_ptr<Scan> scan;
        std::vector<FramePtr> frames;
        std::uint64_t start = 0;
        bool last = false, flush = false, anchored = false;
    };
    struct Render {
        Job job;
        std::vector<y07::DecodedFrame> decoded;
        std::vector<Pose> direct;
        std::string error;
        bool modelFailure = false;
        const char *unresolved = nullptr;
        size_t deferred = 0;
        std::future<MetricMotion::Preparation> paperPreparation;
    };
    std::shared_ptr<Budget> budget;
    std::unique_ptr<Inference> inference;
    mutable std::mutex mutex;
    std::mutex paperPreparationMutex;
    std::condition_variable cv;
    std::map<ScanId, std::shared_ptr<Scan>> scans;
    std::deque<Render> renders;
    ScanId next = 1, capturing = 0;
    bool stopping = false, preDone = false, npuDone = false, blocked = false;
    bool preBusy = false, inferBusy = false, renderBusy = false, warmRequested = false;
    bool prepareRequested = false;
    ModelPreparation preparation;
    std::thread preThread, npuThread, renderThread;
    std::vector<float> brightnessScratch;
    std::size_t rawPeak = 0, selectedPeak = 0, queuedPeak = 0;
    explicit Impl(std::unique_ptr<Inference> i, Limits l, bool imageOnly = false)
        : budget(std::make_shared<Budget>(l)), inference(std::move(i)) {
        if ((!inference && !imageOnly) || !l.maxSessions || l.maxSessions > 4)
            throw std::invalid_argument("invalid_stream_limits");
        brightnessScratch.reserve(160 * 288);
        cv::setNumThreads(1);
        cv::ocl::setUseOpenCL(false);
        try {
            preThread = std::thread([this] { preLoop(); });
            npuThread = std::thread([this] { npuLoop(); });
            renderThread = std::thread([this] { renderLoop(); });
        } catch (...) {
            {
                std::lock_guard<std::mutex> guard(mutex);
                stopping = true;
                cv.notify_all();
            }
            if (preThread.joinable())
                preThread.join();
            if (npuThread.joinable())
                npuThread.join();
            if (renderThread.joinable())
                renderThread.join();
            throw;
        }
    }
    ~Impl() {
        stop();
    }
    static void emit(const std::shared_ptr<Scan> &s, Event::Kind k, const char *why = "",
                     const FramePtr &f = {}, const cv::Matx33d *h = nullptr) noexcept {
        if (!s->cb.event)
            return;
        Event e{};
        e.kind = k;
        e.scan = s->id;
        e.reason = why;
        if (f) {
            e.sequence = f->sequence;
            e.timestamp = f->timestamp;
            e.selectedIndex = f->index;
        }
        if (h)
            std::copy(std::begin(h->val), std::end(h->val), e.rawToCanvas.begin());
        try {
            s->cb.event(e);
        } catch (...) { /* Callback exceptions never kill processing. */
        }
    }
    void stopCapture(const std::shared_ptr<Scan> &s, const char *reason, bool hard = false) {
        std::lock_guard<std::mutex> l(mutex);
        blocked = true;
        auto request = [&](const std::shared_ptr<Scan> &target) {
            if (!target->capacity) {
                target->capacity = true;
                target->pendingStop = reason;
                target->capacityReason = reason;
                // Stop admitting new frames, but drain every already accepted
                // frame through selection and the normal final window.
                target->sealed = true;
                if (capturing == target->id) capturing = 0;
            }
        };
        request(s);
        if (hard) {
            s->sealed = true;
            if (capturing == s->id)
                capturing = 0;
        }
        if (capturing)
            request(scans.at(capturing));
        cv.notify_all();
    }
    void select(const std::shared_ptr<Scan> &s, FramePtr f, const cv::Mat &upright,
                const cv::Mat &reduced, Pages &scratch, bool freshContact = false) {
        if (s->cancelled) return;
        f->index = s->selected++;
        const bool reusable = f->fullField() && f->model.size();
        if (!reusable)
            f->model.allocate(80 * f->thumbnailHeight(), budget, budget->frames);
        auto match = f->thumbnail();
        cv::Mat small;
        const auto &config = s->result->config;
        const bool estimated = config.motionAwareSelection && config.normalizeDimPaper &&
                               !config.diagnosticAcceptAll;
        if (!reduced.empty()) {
            // The input thumbnail occupies the first slot until copied into match.
            cv::Mat native(160, 288, CV_8UC1, scratch.bytes() + 80 * 144);
            small = cv::Mat(288, 160, CV_8UC1, scratch.bytes() + 80 * 144 + 160 * 288);
            resizeCamera(f->raw(), native, 288, 160);
            cv::rotate(native, small, cv::ROTATE_90_COUNTERCLOCKWISE);
        } else if (!estimated && f->fullField())
            cv::resize(upright, small, {160, 120}, 0, 0, cv::INTER_AREA);
        else if (!estimated || (!f->fullField() && !f->darkPaper.enabled()))
            resizeCamera(upright, small, 160, 288);
        if (estimated) s->lastDarkPaper = f->darkPaper;
        else if (config.liftDarkPaper || config.normalizeDimPaper) {
            penchat_scan::PaperHistogram histogram;
            for (int y = 0; y < small.rows; y += 4)
                for (int x = 0; x < small.cols; x += 4)
                    histogram.add(small.ptr<std::uint8_t>(y)[x]);
            if(s->result->config.normalizeDimPaper) {
                f->darkPaper=penchat_scan::DarkPaperTone::estimateDimWhite(histogram);
                f->darkPaper.stabilizeDimWhite(s->lastDarkPaper);
            } else {
                f->darkPaper = penchat_scan::DarkPaperTone::estimate(histogram);
                f->darkPaper.stabilize(s->lastDarkPaper);
            }
            s->lastDarkPaper = f->darkPaper;
        }
        const bool reuseContact = freshContact && !f->darkPaper.enabled() &&
                                  !s->selector.contactSample.empty();
        if (reuseContact) {
            s->selector.contactSample.copyTo(match);
        } else if (!reduced.empty()) {
            reduced.copyTo(match);
        } else if (f->fullField()) {
            if (!reusable) {
                cv::resize(upright, match, match.size(), 0, 0, cv::INTER_AREA);
                if (f->darkPaper.enabled())
                    f->darkPaper.apply(match.data, match.data, match.total());
            }
        } else if ((config.normalizeDimPaper || config.hybridMotion) && f->darkPaper.enabled()) {
            const auto lookup=f->darkPaper.lookupTable();
            resizeCameraTone(upright,match,80,144,lookup.data());
        } else
            resizeCamera(upright, match, 80, 144);
        // Estimate before queueing. Dim-white mode uses one curve for the
        // model and render; the original sensor owner stays unmodified.
        if (!f->fullField() && !f->darkPaper.enabled())
            try {
                f->brightness = pen_photo::brightness_neon(small.ptr<std::uint8_t>(), 160, 288,
                                                           s->result->config.calibration->gain.data(),
                                                           brightnessScratch, s->neutralGain);
            } catch (const std::runtime_error &) {
                f->brightness = 1;
                emit(s, Event::Kind::Error, "insufficient_paper_background_retained", f);
            }
        const auto began = std::chrono::steady_clock::now();
        if (config.hybridMotion)
            s->motion.observe(*f, config.uprightPaper, reuseContact ? &s->selector.previous : nullptr);
        if (config.hybridMotion) {
            std::lock_guard<std::mutex> l(s->result->mutex);
            s->result->count.observationUs += std::chrono::duration_cast<std::chrono::microseconds>(
                                                  std::chrono::steady_clock::now() - began)
                                                  .count();
        }
        // Three native exposures allow a conflicting icon anchor to be
        // checked before publication. A short tap still drains on seal.
        if (config.hybridMotion && PaperSpace(config).contact() &&
            f->index < 3) {
            s->gap.push_back(std::move(f));
            if (s->gap.size() == 3) {
                ImageMotion::recheckStart(*s->gap[0], *s->gap[1], *s->gap[2]);
                flushGap(s);
            }
        } else if (!s->gap.empty() || (f->links && f->links->gapUs)) {
            s->gap.push_back(std::move(f));
            if (ImageMotion::finishGap(s->gap))
                flushGap(s);
        } else
            publish(s, std::move(f));
    }
    void flushGap(const std::shared_ptr<Scan> &s) {
        for (auto &f : s->gap)
            publish(s, std::move(f));
        s->gap.clear();
    }
    void publish(const std::shared_ptr<Scan> &s, FramePtr f) {
        {
            std::lock_guard<std::mutex> l(s->result->mutex);
            if (f->links && f->links->wideRecovered)
                ++s->result->count.wideRecovered;
            if (f->links) {
                auto &count = s->result->count;
                if (f->links->texture)
                    ++count.textureSteps;
                if (f->links->textureSpan)
                    ++count.textureSpans;
                if (f->links->ruleTravel > 0)
                    ++count.ruleSteps;
                if (f->links->ambiguous) {
                    if (!count.missingLinks)
                        count.firstMissingSequence = f->sequence;
                    ++count.missingLinks;
                    count.lastMissingSequence = f->sequence;
                }
            }
            ++s->result->count.selected;
        }
        emit(s, Event::Kind::Selected, "", f);
        {
            std::lock_guard<std::mutex> lock(mutex);
            s->prepared.push_back(std::move(f));
            selectedPeak = std::max(selectedPeak, s->prepared.size());
            queuedPeak = std::max(queuedPeak, s->raw.size() + s->prepared.size());
            cv.notify_all();
        }
    }

    void filtered(const std::shared_ptr<Scan> &s, const FramePtr &f) {
        {
            std::lock_guard<std::mutex> l(s->result->mutex);
            ++s->result->count.filtered;
        }
        emit(s, Event::Kind::Filtered, "original_selection", f);
    }
    cv::Mat rotateFrame(const FramePtr &f, Pages &scratch, Rotation rotation) {
        cv::Mat source = f->raw();
        if (rotation == Rotation::None) return source;
        const auto bytes = std::size_t(f->width) * f->height;
        if (scratch.size() < bytes) { scratch.clear(); scratch.allocate(bytes, budget, budget->other); }
        const bool quarter = rotation != Rotation::HalfTurn;
        cv::Mat out(quarter ? f->width : f->height, quarter ? f->height : f->width, CV_8UC1, scratch.bytes());
        cv::rotate(source, out, rotation == Rotation::Clockwise90 ? cv::ROTATE_90_CLOCKWISE :
                   rotation == Rotation::HalfTurn ? cv::ROTATE_180 : cv::ROTATE_90_COUNTERCLOCKWISE);
        return out;
    }
    // On quarter-turned RK sensors, reduce the Y plane before rotation.
    // Reuse the anti-aliased view for frame selection and tracking.
    cv::Mat observation(const FramePtr &frame, const Config &config, Pages &scratch, cv::Mat &reduced) {
        if (!inference && config.rotation == Rotation::CounterClockwise90 &&
            config.motionAwareSelection && !config.normalizeDimPaper && !config.liftDarkPaper) {
            // Reserve the thumbnail and the two reusable work views once.
            // On admission failure the normal memory-stop path retains the scan.
            constexpr size_t bytes = 80 * 144 + 2 * 160 * 288;
            if (scratch.size() < bytes) {
                scratch.clear();
                scratch.allocate(bytes, budget, budget->other);
            }
            cv::Mat native(80, 144, CV_8UC1, scratch.bytes() + 80 * 144);
            reduced = cv::Mat(144, 80, CV_8UC1, scratch.bytes());
            cv::resize(frame->raw(), native, {144, 80}, 0, 0, cv::INTER_AREA);
            cv::rotate(native, reduced, cv::ROTATE_90_COUNTERCLOCKWISE);
            return {};
        }
        return rotateFrame(frame, scratch, config.rotation);
    }
    // On a gated sensor the lamp can turn on partway through a readout.
    // The exposure boundary looks like a strong printed rule after rotation.
    // Only consider the first few source frames, before the first selection.
    static bool weakStart(const cv::Mat &view) {
        int dark = 0, lit = 0, detail = 0, edge = 0, bright = 0;
        const int rows = (view.rows - 4) / 2;
        int64_t energy = 0, curvature = 0;
        for (int x = 0; x < view.cols; ++x) {
            int black = 0, paper = 0, shadow = 0, white = 0, flat = 0;
            for (int y = 2; y < view.rows - 2; y += 2) {
                const int v = view.ptr<uint8_t>(y)[x];
                black += v <= 10;
                shadow += v <= 18;
                // Some sensors expose an unlit band at a raised black
                // level. Keep a dark page with genuine transverse detail.
                flat += v <= 29 && std::abs(view.ptr<uint8_t>(y - 2)[x] -
                                             view.ptr<uint8_t>(y + 2)[x]) <= 3;
                white += v >= 64;
                paper += v >= 20;
                if (x && x + 1 < view.cols) {
                    const int a = view.ptr<uint8_t>(y)[x - 1], b = view.ptr<uint8_t>(y)[x + 1];
                    const int c = view.ptr<uint8_t>(y - 1)[x], d = view.ptr<uint8_t>(y + 1)[x];
                    const int dx = b - a, dy = d - c;
                    const int xx = 2 * v - a - b, yy = 2 * v - c - d;
                    energy += dx * dx + dy * dy;
                    curvature += xx * xx + yy * yy;
                }
                // Across a straight light boundary there is no transverse
                // detail. A real glyph or a horizontal rule supplies it.
                detail += std::abs(view.ptr<uint8_t>(y - 2)[x] - view.ptr<uint8_t>(y + 2)[x]) >= 10;
            }
            // A partial lamp exposure can still carry readable text on
            // the bright side. Require a continuous, nearly black band
            // from the readout edge, not an interior table line.
            if (x == edge && (shadow * 20 >= rows * 19 || flat * 20 >= rows * 19)) ++edge;
            bright += white * 2 >= rows;
            dark += black * 10 >= rows * 9;
            lit += paper * 2 >= rows;
        }
        // During a rolling lamp transition a nearly black, textureless
        // prefix may occupy the entire frame except the last few columns.
        // A later clear exposure replaces it; a single tap still drains.
        if (edge * 4 >= view.cols * 3 && bright > 0)
            return true;
        // A late lamp edge can also leave almost the whole frame dark
        // with a ramp at the *opposite* end of the readout. Require a
        // narrow, coherent rise to the last column, not a bright glyph
        // or an interior table rule on dark paper.
        if (bright && bright * 8 <= view.cols && view.cols >= 16) {
            int rising = 0;
            for (int y = 2; y < view.rows - 2; y += 2) {
                const auto *end = view.ptr<uint8_t>(y) + view.cols;
                const int inner = end[-1 - view.cols / 8];
                rising += inner < 64 && end[-1] >= 80 && end[-1] - inner >= 40 &&
                          end[-1] - end[-3] >= 16;
            }
            if (rising * 4 >= rows * 3)
                return true;
        }
        // A diffuse bright/dark transition has little sharp detail
        // relative to its gradients. Keep a clear first frame immediately.
        const bool blurred = energy > int64_t(view.total()) * 16 && curvature * 5 < energy;
        const bool split = edge * 12 >= view.cols && bright * 5 >= view.cols;
        return split || (lit >= 2 && (dark * 2 >= view.cols ||
                                     (detail < 8 && energy > 30000) || blurred));
    }
    // A lamp transition can leave a few strong but unusable silhouettes
    // on a nearly saturated readout. Only test the short startup interval.
    static bool clippedStart(const cv::Mat &view) {
        int clipped = 0, samples = 0;
        for (int y = 1; y < view.rows; y += 3) {
            const auto *row = view.ptr<uint8_t>(y);
            for (int x = 1; x < view.cols; x += 3) {
                clipped += row[x] >= 253;
                ++samples;
            }
        }
        return samples && clipped * 5 >= samples * 4;
    }
    void preLoop() {
        Pages rotated;
        for (;;) {
            std::shared_ptr<Scan> s;
            FramePtr f;
            bool finish = false;
            const char *notice = nullptr;
            {
                std::unique_lock<std::mutex> l(mutex);
                cv.wait(l, [&] {
                    for (auto &e : scans)
                        if (e.second->pendingStop || (!e.second->preprocessed &&
                                                      (!e.second->raw.empty() || e.second->sealed)))
                            return true;
                    return stopping;
                });
                for (auto &e : scans)
                    if (e.second->pendingStop) {
                        s = e.second;
                        notice = s->pendingStop;
                        s->pendingStop = nullptr;
                        break;
                    }
                for (auto &e : scans)
                    if (!s && !e.second->preprocessed) {
                        s = e.second;
                        break;
                    }
                if (!s) {
                    if (stopping)
                        break;
                    continue;
                }
                if (notice) {
                } else if (!s->raw.empty()) {
                    f = std::move(s->raw.front());
                    s->raw.pop_front();
                } else if (s->sealed)
                    finish = true;
                else {
                    cv.wait(l);
                    continue;
                }
                preBusy = true;
            }
            if (notice) {
                {
                    std::lock_guard<std::mutex> lock(s->result->mutex);
                    if (s->result->failure.empty())
                        s->result->failure = notice;
                }
                emit(s, Event::Kind::StopRequested, notice);
                s.reset();
                { std::lock_guard<std::mutex> lock(mutex); preBusy = false; cv.notify_all(); }
                continue;
            }
            try {
                if (f && s->cancelled) {
                    // Explicit user discard, distinct from a resource stop.
                    f.reset();
                } else if (f) {
                    cv::Mat reduced;
                    auto upright = observation(f, s->result->config, rotated, reduced);
                    const bool all=s->result->config.diagnosticAcceptAll;
                    const auto &config = s->result->config;
                    if (!s->seen) s->firstSourceTime = f->timestamp;
                    if (config.motionAwareSelection && !all && config.checkInitialExposure &&
                        !s->selected && s->seen < 4 &&
                        f->timestamp >= s->firstSourceTime &&
                        uint64_t(f->timestamp) - uint64_t(s->firstSourceTime) <= 60000 &&
                        (reduced.empty() ? clippedStart(upright) : weakStart(reduced))) {
                        // Reuse the pending endpoint owner. A short tap with
                        // no replacement still keeps its last observation.
                        if (s->first) filtered(s, s->first);
                        s->first = std::move(f);
                        ++s->seen;
                        std::lock_guard<std::mutex> lock(s->result->mutex);
                        ++s->result->count.startupCandidates;
                    } else if (config.motionAwareSelection && !all) {
                        const bool accepted = s->selector.acceptMotion(
                            upright, s->result->config.normalizeDimPaper ? &f->darkPaper : nullptr,
                            &s->lastDarkPaper, f->fullField() ? f.get() : nullptr, reduced, &s->motion,
                            f.get(), PaperSpace(config).contact());
                        if (!accepted) {
                            std::lock_guard<std::mutex> lock(s->result->mutex);
                            auto &c = s->result->count;
                            if (!s->selector.motionEligible()) ++c.blankFrames;
                            else if (s->selector.duplicate) ++c.staticFrames;
                            else ++c.tailFrames;
                        }
                        ++s->seen;
                        if(!s->selector.motionEligible())filtered(s,f);
                        else {
                            if(s->first){filtered(s,s->first);s->first.reset();}
                            if (accepted)
                                select(s, f, upright, reduced, rotated,
                                       PaperSpace(config).contact());
                            else if(s->selector.motionTail())s->first=f;
                            else filtered(s,f);
                        }
                    } else {
                        const bool accepted=all || s->selector.accept(upright);
                        if (s->first) {
                            filtered(s, s->first);
                            s->first.reset();
                        }
                        if (s->seen++ == 0 && !all)
                            s->first = f;
                        else if (accepted)
                            select(s, f, upright, reduced, rotated);
                        else
                            filtered(s, f);
                    }
                } else if (finish) {
                    if (s->first && !s->cancelled) {
                        auto raw = s->first;
                        cv::Mat reduced;
                        auto upright = observation(raw, s->result->config, rotated, reduced);
                        if (raw->fullField() && raw->hasCoarseShift && raw->coarseShift.dot(raw->coarseShift) <= 2 &&
                            emptyPaperEndpoint(raw->raw())) {
                            filtered(s, raw);
                            std::lock_guard<std::mutex> lock(s->result->mutex);
                            ++s->result->count.blankFrames;
                        } else if ((s->result->config.motionAwareSelection && !s->result->config.diagnosticAcceptAll) ||
                            Selection::texture(s->selector.previous) >= 100)
                            select(s, raw, upright, reduced, rotated);
                        else
                            filtered(s, raw);
                        s->first.reset();
                    }
                    s->first.reset();
                    if (!s->cancelled)
                        flushGap(s);
                    s->gap.clear();
                    s->selector.previous.release();
                    s->motion = {};
                    rotated.clear();
                    std::vector<float>().swap(brightnessScratch);
                    {
                        std::lock_guard<std::mutex> l(mutex);
                        s->preprocessed = true;
                        cv.notify_all();
                    }
                }
            } catch (const std::exception &e) {
                // Retain uniquely tagged sources and clear a failed window;
                // it must never grow past 32 after an allocation exception.
                s->broken = true;
                auto keep = [&](const FramePtr &frame) {
                    if (!frame)
                        return;
                    if (frame->index == std::uint64_t(-1))
                        frame->index = s->selected++;
                    {
                        std::lock_guard<std::mutex> lock(s->result->mutex);
                        s->result->count.selected = s->selected;
                    }
                    retain(s, frame);
                };
                keep(f);
                keep(s->first);
                for (const auto &pending : s->gap)
                    keep(pending);
                s->gap.clear();
                s->first.reset();
                const auto memory = dynamic_cast<const MemoryError *>(&e);
                stopCapture(s, memory ? memory->reason : "preprocessing_allocation_or_conversion_failure");
                emit(s, Event::Kind::Error, "preprocessing_failure");
            }
            f.reset(); s.reset();
            { std::lock_guard<std::mutex> lock(mutex); preBusy = false; cv.notify_all(); }
        }
        {
            std::lock_guard<std::mutex> l(mutex);
            preDone = true;
            cv.notify_all();
        }
    }
    bool idleLocked() const {
        if (capturing || !renders.empty() || preBusy || inferBusy || renderBusy)
            return false;
        for (auto &e : scans)
            if (!e.second->npuSealed)
                return false;
        return true;
    }
    std::shared_ptr<Scan> batchReady() const {
        for (const auto &entry : scans) {
            const auto &s = entry.second;
            if (!s->npuSealed && (s->prepared.size() + s->window.size() >= 32 || s->preprocessed))
                return s;
        }
        return {};
    }
    // A locally broken link is not a pen-up event. Find a run that
    // independently establishes forward motion before opening a new
    // coordinate system. Never extrapolate through the failed link.
    static bool restartable(const std::vector<FramePtr> &frames, size_t i, size_t end) {
        if (i + 3 > end)
            return false;
        const auto &a = frames[i + 1]->links, &b = frames[i + 2]->links;
        if (!a || !b || a->ambiguous || b->ambiguous || a->estimated || b->estimated)
            return false;
        const cv::Vec3d centre(40, frames[i]->thumbnailHeight() * .5, 1);
        double travel = 0;
        for (const auto *link : {a.get(), b.get()}) {
            const auto at = link->adjacent.local * centre;
            const double step = at[0] / at[2] - centre[0];
            if (!std::isfinite(step) || step < -.25)
                return false;
            travel += step;
        }
        if (travel <= 3)
            return false;
        if (a->adjacent.count || b->adjacent.count || ImageMotion::anchoredSpan(*a, *b))
            return true;
        // Do not discard the leading edge of a diagram just because
        // all of its corners enter a few frames later. The rule run
        // must lead directly to a measured 2-D anchor within one field.
        if (!a->ruleTravel && !b->ruleTravel)
            return false;
        for (size_t j = i + 3; j < end && travel < 80; ++j) {
            const auto &link = frames[j]->links;
            if (!link || link->ambiguous || link->estimated)
                return false;
            const auto at = link->adjacent.local * centre;
            const double dx = at[0] / at[2] - centre[0];
            if (!(dx > 0 && travel + dx <= 80))
                return false;
            if (link->adjacent.count >= 6 ||
                ImageMotion::anchoredSpan(*frames[j - 1]->links, *link))
                return true;
            if (!link->ruleTravel && !link->texture)
                return false;
            travel += dx;
        }
        return false;
    }

    // Reuse the original frame owners. The batch thread is the only
    // consumer of window/prepared; queued render jobs stay in order.
    void resumeAfterBreak(Render &render) {
        auto &job = render.job;
        auto &s = *job.scan;
        const auto &frames = job.frames;
        const size_t drawn = std::max(job.anchored ? size_t(8) : size_t(0), render.direct.size());
        size_t next = std::max(size_t(1), drawn);
        while (next + 2 < frames.size() && !restartable(frames, next, frames.size()))
            ++next;
        // With the tip still down the final pair can acquire evidence in
        // the next window. At a real seal retain unsupported originals.
        if (job.last && next + 2 >= frames.size())
            return;
        if (next >= frames.size())
            return;
        std::lock_guard<std::mutex> lock(mutex);
        if (s.cancelled || s.broken || stopping)
            return;
        // Build first, so allocation failure cannot leave half of a window.
        std::deque<FramePtr> suffix(frames.begin() + next, frames.end());
        s.window.swap(suffix);
        s.start = s.window.front()->index;
        s.haveBatch = false;
        s.npuSealed = false;
        job.last = false;
        render.deferred = s.window.size();
        cv.notify_all();
    }
    void npuLoop() {
        bool opened = false, idleArmed = false;
        auto idleSince = std::chrono::steady_clock::now();
        for (;;) {
            Job job;
            {
                std::unique_lock<std::mutex> l(mutex);
                while (!batchReady() && !preDone) {
                    if (warmRequested || prepareRequested) {
                        const bool fullWarmup = prepareRequested;
                        prepareRequested = false;
                        warmRequested = false;
                        inferBusy = true;
                        l.unlock();
                        const auto started = std::chrono::steady_clock::now();
                        std::string error;
                        try {
                            if (inference && !opened) {
                                inference->open();
                                opened = true;
                                budget->loaded = true;
                            }
                            if (!inference) {
                                // Exercise the same CPU matching primitives on the owner thread,
                                // before capture. This does not allocate a scan or a model.
                                cv::Mat page(60, 80, CV_8U);
                                cv::RNG rng(17);
                                rng.fill(page, cv::RNG::UNIFORM, 0, 256);
                                cv::Mat reduced;
                                cv::GaussianBlur(page, reduced, {3, 3}, 0);
                                std::vector<cv::Point2f> points;
                                cv::goodFeaturesToTrack(reduced, points, 48, .025, 5);
                                if (points.size() < 6)
                                    throw std::runtime_error("paper_motion_initialization_failed");
                            } else if (fullWarmup) {
                                // Same contract as a normal full batch; no output is
                                // decoded or committed to a scan. Reclaim temporaries
                                // before opening V4L2, while retaining the context.
                                std::array<std::uint8_t, 80 * 144> gray{};
                                gray.fill(180);
                                NetworkBatch batch;
                                batch.validCount = 32;
                                batch.gray.fill(gray.data());
                                Heads heads;
                                inference->infer(batch, heads);
                            }
                        } catch (const std::exception &e) {
                            error = e.what();
                            if (error.empty()) error = "model_preparation_failed";
                            if (inference)
                                inference->close();
                            opened = false;
                            budget->loaded = false;
                        } catch (...) {
                            error = "model_preparation_failed";
                            if (inference)
                                inference->close();
                            opened = false;
                            budget->loaded = false;
                        }
                        l.lock();
                        if (fullWarmup) {
                            preparation.state = error.empty() ? ModelState::Ready : ModelState::Failed;
                            preparation.error = std::move(error);
                            preparation.elapsedUs = std::chrono::duration_cast<std::chrono::microseconds>(
                                std::chrono::steady_clock::now() - started).count();
                        }
                        inferBusy = false;
                        idleArmed = false;
                        cv.notify_all();
                        continue;
                    }
                    if (opened && budget->limits.idleModelMs && idleLocked()) {
                        if (!idleArmed) {
                            idleSince = std::chrono::steady_clock::now();
                            idleArmed = true;
                        }
                        auto deadline =
                            idleSince + std::chrono::milliseconds(budget->limits.idleModelMs);
                        if (cv.wait_until(l, deadline) == std::cv_status::timeout && idleLocked()) {
                            l.unlock();
                            if (inference)
                                inference->close();
                            opened = false;
                            budget->loaded = false;
                            l.lock();
                            preparation = {};
                        }
                    } else {
                        idleArmed = false;
                        cv.wait(l);
                    }
                }
                auto s = batchReady();
                if (!s && preDone) break;
                if (!s) continue;
                while (s->window.size() < 32 && !s->prepared.empty()) {
                    s->window.push_back(std::move(s->prepared.front()));
                    s->prepared.pop_front();
                }
                const bool full = s->window.size() == 32;
                const bool flush = !full && s->haveBatch && s->window.size() == 8;
                job = {s, {s->window.begin(), s->window.end()}, s->start, !full, flush, s->haveBatch};
                if (full) {
                    for (unsigned n = 0; n < 24; ++n) s->window.pop_front();
                    s->start += 24; s->haveBatch = true;
                } else {
                    s->window.clear(); s->npuSealed = true;
                }
                idleArmed = false;
                inferBusy = true;
                cv.notify_all();
            }
            Render render;
            render.job = std::move(job);
            auto &result = *render.job.scan->result;
            const bool restarting = !inference && !render.job.anchored && render.job.start;
            if (restarting && render.job.frames.size() == 1)
                render.unresolved = "paper_motion_missing";
            if (result.config.hybridMotion && !render.job.scan->broken &&
                !render.job.flush && render.job.frames.size() > 1) {
                try {
                    ImageMotion::Fallback reason;
                    ImageMotion::SpanChecks checks;
                    bool direct = ImageMotion::propose(render.job.frames, render.direct, &reason, &checks);
                    // An ambiguous link entirely inside the eight locked
                    // anchors was handled by the previous window already.
                    // Require the boundary link and every new frame.
                    const auto &frames = render.job.frames;
                    if (!direct && render.job.anchored && frames.size() > 8 &&
                        (frames.front()->fullField() || !inference) &&
                        result.config.metricPaperMotion) {
                        std::vector<FramePtr> suffix(frames.begin() + 7, frames.end());
                        direct = ImageMotion::propose(suffix, render.direct, &reason, &checks);
                    }
                    if (!direct && !inference) {
                        // Do not extrapolate across a missing link. Find the longest
                        // independently verifiable prefix within this 32-frame window.
                        render.unresolved =
                            reason == ImageMotion::Fallback::Conflict ? "paper_motion_conflict"
                            : reason == ImageMotion::Fallback::Sparse ? "paper_motion_sparse"
                                                                      : "paper_motion_missing";
                        if (reason == ImageMotion::Fallback::MissingLink) {
                            const auto first = frames.begin() + (render.job.anchored ? 8 : 1);
                            const auto missing = std::find_if(first, frames.end(), [](const FramePtr &f) {
                                return f->links && f->links->ambiguous;
                            });
                            if (missing != frames.end() && (*missing)->links->reflection)
                                render.unresolved = "paper_motion_glare";
                        }
                        if (reason == ImageMotion::Fallback::Sparse &&
                            sparseReflection(frames, render.job.anchored ? 8 : 0))
                            render.unresolved = "paper_motion_glare";
                        std::vector<FramePtr> prefix(frames.begin(), frames.end());
                        const unsigned minimum = render.job.anchored ? 8 : 2;
                        while (prefix.size() > minimum) {
                            prefix.pop_back();
                            if (ImageMotion::propose(prefix, render.direct, nullptr, &checks))
                                break;
                        }
                    }
                    if (restarting && !restartable(frames, 0, render.direct.size())) {
                        render.direct.clear();
                        render.unresolved = "paper_motion_missing";
                        direct = false;
                        reason = ImageMotion::Fallback::MissingLink;
                    }
                    if (render.unresolved)
                        resumeAfterBreak(render);
                    std::lock_guard<std::mutex> lock(result.mutex);
                    result.count.lastWindow = render.job.start;
                    result.count.lastImageOnly = direct;
                    if (direct) ++result.count.imageWindows;
                    else {
                        if (inference)
                            ++result.count.assistedWindows;
                        switch (reason) {
                        case ImageMotion::Fallback::MissingLink:
                            ++result.count.missingLinkWindows;
                            break;
                        case ImageMotion::Fallback::Conflict:
                            ++result.count.conflictingWindows;
                            break;
                        case ImageMotion::Fallback::Sparse:
                            ++result.count.sparseWindows;
                            break;
                        }
                    }
                } catch (const std::exception &) {
                    render.error = "image_motion_failed";
                }
            }
            // Only an uncertain window needs network input. Never overwrite
            // a thumbnail shared by the preceding render or the next window.
            Pages auxiliary;
            if (inference && result.config.networkWidth && render.direct.empty() &&
                render.error.empty() && !render.job.scan->broken && !render.job.flush &&
                render.job.frames.size() > 1) {
                try {
                    auxiliary.allocate(80 * 144 * render.job.frames.size(), budget, budget->other);
                    for (unsigned i = 0; i < render.job.frames.size(); ++i) {
                        auto &frame = *render.job.frames[i];
                        cv::Mat input(144, 80, CV_8UC1, auxiliary.bytes() + i * 80 * 144);
                        auto lut = frame.darkPaper.lookupTable();
                        resizeCameraTone(frame.raw()(frame.modelField), input, 80, 144, lut.data());
                    }
                } catch (const std::exception &e) {
                    render.error = e.what();
                }
            }
            if (inference && render.error.empty() && render.direct.empty() &&
                result.config.metricPaperMotion && !render.job.scan->broken && !render.job.flush &&
                render.job.frames.size() > 1) {
                try {
                    const auto scan=render.job.scan;
                    const auto frames=render.job.frames;
                    render.paperPreparation=std::async(std::launch::async,[this,scan,frames] {
                        // Render queue backpressure bounds outstanding tasks.
                        // Serial preparation makes overlap caches single-writer;
                        // at most its two existing feature lanes do CPU work.
                        std::lock_guard<std::mutex> lock(paperPreparationMutex);
                        return MetricMotion::prepare(frames,budget,&scan->broken);
                    });
                } catch(const std::exception&) {
                    render.error="paper_features_launch_failed";
                }
            }
            if (inference && render.error.empty() && render.direct.empty() &&
                !render.job.scan->broken && !render.job.flush && render.job.frames.size() > 1) {
                try {
                    if (render.job.frames.size() > 32)
                        throw std::runtime_error("internal_batch_overflow");
                    if (!opened) {
                        inference->open();
                        opened = true;
                        budget->loaded = true;
                    }
                    NetworkBatch batch;
                    batch.validCount = render.job.frames.size();
                    for (unsigned i = 0; i < batch.validCount; ++i)
                        batch.gray[i] = auxiliary.size() ? auxiliary.bytes() + i * 80 * 144
                                                         : render.job.frames[i]->match();
                    Heads heads;
                    const auto inferStarted=std::chrono::steady_clock::now();
                    inference->infer(batch, heads);
                    const auto inferDone=std::chrono::steady_clock::now();
                    const auto timing=inference->timing();
                    if (inference->managedBytes() > 6 * MiB)
                        throw std::runtime_error("backend_feature_budget_exceeded");
                    std::array<y07::FloatHead, 9> views;
                    for (unsigned h = 0; h < 9; ++h)
                        views[h] = {heads[h].data(), heads[h].size()};
                    render.decoded = y07::decodeBatch(views, 32);
                    {
                        std::lock_guard<std::mutex> l(render.job.scan->result->mutex);
                        ++render.job.scan->result->count.inferenceBatches;
                        auto&count=render.job.scan->result->count;
                        count.inferenceUs+=std::chrono::duration_cast<std::chrono::microseconds>(inferDone-inferStarted).count();
                        count.modelInputUs+=timing.inputUs;count.modelRunUs+=timing.runUs;count.modelOutputUs+=timing.outputUs;
                    }
                } catch (const std::exception &e) {
                    render.error = e.what();
                    render.modelFailure = true;
                    inference->close();
                    opened = false;
                    budget->loaded = false;
                    {
                        std::lock_guard<std::mutex> guard(mutex);
                        preparation.state = ModelState::Failed;
                        preparation.error = render.error;
                    }
                }
            }
            {
                std::unique_lock<std::mutex> l(mutex);
                cv.wait(l, [&] { return renders.size() < 2; });
                renders.push_back(std::move(render));
                inferBusy = false;
                idleSince = std::chrono::steady_clock::now();
                cv.notify_all();
            }
        }
        if (inference)
            inference->close();
        budget->loaded = false;
        {
            std::lock_guard<std::mutex> l(mutex);
            preparation = {};
            npuDone = true;
            cv.notify_all();
        }
    }
    void retain(const std::shared_ptr<Scan> &s, const FramePtr &f) {
        if (!f || s->cancelled) return;
        auto &r = *s->result;
        std::lock_guard<std::mutex> l(r.mutex);
        if (f->index < s->nextPaint)
            return;
        auto it = std::lower_bound(r.unlocated.begin(), r.unlocated.end(), f->index,
                                   [](auto &a, std::uint64_t i) { return a->index < i; });
        if (it == r.unlocated.end() || (*it)->index != f->index) {
            r.unlocated.insert(it, f);
            ++r.count.unlocated;
        }
    }
    void renderLoop() {
        Pages correctedPages;
        for (;;) {
            Render render;
            {
                std::unique_lock<std::mutex> l(mutex);
                cv.wait(l, [&] { return !renders.empty() || npuDone; });
                if (renders.empty())
                    break;
                render = std::move(renders.front());
                renders.pop_front();
                renderBusy = true;
                cv.notify_all();
            }
            auto &job = render.job;
            auto s = job.scan;
            auto &r = *s->result;
            const bool restart = job.start && !job.anchored;
            if (restart && !s->broken) {
                // Account only for previous windows. This same window may
                // also have a failed link *after* its verified prefix.
                std::lock_guard<std::mutex> lock(r.mutex);
                if (!s->broken)
                    s->nextPaint = r.count.committed + r.count.unlocated;
            }
            if (render.unresolved && !s->broken) {
                auto n = render.direct.size();
                if (job.anchored && n <= 8) {
                    // The previous window has already located these eight owners.
                    n = 8;
                    job.flush = true;
                }
                for (auto i = n; i < job.frames.size() - render.deferred; ++i)
                    retain(s, job.frames[i]);
                job.frames.resize(n);
            }
            if (restart && !s->broken) {
                s->quality.clear();
                s->metric.clear();
            }
            if (!render.error.empty()) {
                s->broken = true;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    s->sealed = true;
                    if (capturing == s->id) capturing = 0;
                    cv.notify_all();
                }
                emit(s, Event::Kind::StopRequested, render.modelFailure ? "rknn_inference_failed" : "paper_features_launch_failed");
                std::lock_guard<std::mutex> l(r.mutex);
                if (r.failure.empty())
                    r.failure = render.error;
            }
            try {
                // This also joins cancelled/failed work before any frame/result
                // owner can retire. The future is consumed outside engine locks.
                if(render.paperPreparation.valid()) {
                    const auto prepared=render.paperPreparation.get();
                    std::lock_guard<std::mutex> lock(r.mutex);
                    r.count.posePrepareUs+=prepared.elapsedUs;
                    r.count.posePreparedFrames+=prepared.frames;
                }
                std::vector<Pose> poses;
                if (!s->broken) {
                    if (r.config.hybridMotion && job.frames.size() > 1) {
                        // Both routes advance one paper state. Model coordinates
                        // are local; only the solver owns the frozen overlap.
                        if (job.flush) {
                            poses = s->metric.tail();
                            if (poses.size() != job.frames.size())
                                throw std::runtime_error("metric_tail_range_mismatch");
                            for (unsigned k = 0; k < poses.size(); ++k)
                                if (poses[k].index != job.frames[k]->index)
                                    throw std::runtime_error("metric_tail_identity_mismatch");
                        } else if (!render.direct.empty()) {
                            poses = std::move(render.direct);
                            if (poses.size() != job.frames.size()) {
                                // The render owner alone can read the previous solve.
                                auto overlap = s->metric.tail();
                                if (overlap.size() != 8 || poses.size() + 7 != job.frames.size() ||
                                    poses.front().index != overlap.back().index)
                                    throw std::runtime_error("metric_tail_identity_mismatch");
                                const auto origin = overlap.back().work.inv();
                                overlap.pop_back();
                                for (auto &p : overlap)
                                    p.work = origin * p.work;
                                poses.insert(poses.begin(), overlap.begin(), overlap.end());
                            }
                        } else
                            poses = ImageMotion::localModel(render.decoded, job.frames.size(),
                                                            job.start, *job.frames.front());
                    } else if (job.flush)
                        poses = s->geometry.flush();
                    else if (job.frames.size() == 1)
                        poses.push_back({job.start, cv::Matx33d::eye()});
                    else if (!job.frames.empty())
                        poses = s->geometry.consume(job.start, render.decoded, job.frames.size(),
                                                    job.last);
                    if (r.config.metricPaperMotion && job.frames.size() > 1 && !(job.flush && r.config.hybridMotion)) {
                        if (job.flush) {
                            auto corrected = s->metric.tail();
                            if (corrected.size() != poses.size())
                                throw std::runtime_error("metric_tail_range_mismatch");
                            poses = std::move(corrected);
                        } else {
                            const auto commit = job.last || render.unresolved ? poses.size() : 24;
                            if (!r.config.hybridMotion && !job.last) {
                                auto tail = s->geometry.pending();
                                poses.insert(poses.end(), tail.begin(), tail.end());
                            }
                            auto source = !r.config.hybridMotion ? MetricMotion::Source::Legacy :
                                render.decoded.empty() ? MetricMotion::Source::Image : MetricMotion::Source::Model;
                            poses = s->metric.fit(poses, job.frames, budget, source,
                                                  r.config.uprightPaper, restart);
                            const auto timing = s->metric.timing();
                            {
                                std::lock_guard<std::mutex> lock(r.mutex);
                                r.count.poseFeaturesUs += std::uint64_t(std::llround(timing.featuresMs*1000));
                                r.count.poseMatchingUs += std::uint64_t(std::llround(timing.matchingMs*1000));
                                r.count.poseSolvingUs += std::uint64_t(std::llround(timing.solvingMs*1000));
                                r.count.posePrecisionUs += std::uint64_t(std::llround(timing.precisionMs*1000));
                            }
                            poses.resize(commit);
                        }
                    }
                }
                s->quality.verifyTranslation(r.config.hybridMotion);
                s->quality.fullField(r.config.fullField());
                for (const auto &pose : poses) {
                    if (s->broken)
                        break;
                    if (pose.index < job.start || pose.index - job.start >= job.frames.size())
                        throw std::runtime_error("commit_frame_range_mismatch");
                    auto f = job.frames[pose.index - job.start];
                    bool refined = r.config.metricPaperMotion && s->metric.active();
                    auto work = r.config.refineImagePoses ?
                        s->quality.refine(pose.work, f->match(), budget, refined) : pose.work;
                    const double ruleTravel = f->links ? f->links->ruleTravel : 0;
                    if (r.config.hybridMotion && !inference && !r.config.refineImagePoses &&
                        r.config.rotation == Rotation::CounterClockwise90)
                        work = s->quality.alignRule(work, f->match(), ruleTravel);
                    if (const char *reason = s->quality.accept(work, f->match(), budget, ruleTravel)) {
                        s->broken = true;
                        {
                            std::lock_guard<std::mutex> lock(mutex);
                            s->sealed = true;
                            s->localizationStop = reason;
                            if (capturing == s->id) capturing = 0;
                            cv.notify_all();
                        }
                        {
                            std::lock_guard<std::mutex> lock(r.mutex);
                            if (r.failure.empty()) r.failure = reason;
                            r.geometryDiagnostic = s->quality.diagnostic();
                            r.geometryDiagnostic.frameIndex = f->index;
                            r.geometryDiagnostic.sequence = f->sequence;
                        }
                        emit(s, Event::Kind::StopRequested, reason);
                        break;
                    }
                    const PaperSpace field(r.config);
                    const bool full = field.full;
                    int ow = f->width, oh = f->height;
                    const int workHeight = 2 * field.rows();
                    const auto small = rawToWork(ow, oh, r.config.rotation, 160, workHeight);
                    cv::Mat corrected;
                    if (full) {
                        corrected = f->raw();
                    } else {
                        const auto bytes = std::size_t(f->width) * f->height;
                        if (correctedPages.size() < bytes) {
                            correctedPages.clear();
                            correctedPages.allocate(bytes, budget, budget->other);
                        }
                        corrected = cv::Mat(f->height, f->width, CV_8UC1, correctedPages.bytes());
                        if (f->darkPaper.enabled())
                            f->darkPaper.apply(f->y(), corrected.ptr<uint8_t>(), bytes);
                        else
                            pen_photo::apply_neon(f->y(), corrected.ptr<uint8_t>(), bytes,
                                                  reinterpret_cast<const float *>(r.rawGain.bytes()),
                                                  f->brightness);
                    }
                    if (r.config.rotation == Rotation::Clockwise90 ||
                        r.config.rotation == Rotation::CounterClockwise90)
                        std::swap(ow, oh);
                    double sx = double(ow) / 160, sy = double(oh) / workHeight;
                    cv::Matx33d enlarge(sx, 0, (sx - 1) * .5, 0, sy, (sy - 1) * .5, 0, 0, 1);
                    auto h = enlarge * work * small;
                    bool ok;
                    bool first;
                    {
                        std::lock_guard<std::mutex> l(r.mutex);
                        if (f->index != s->nextPaint)
                            throw std::runtime_error("non_sequential_commit");
                        first = r.count.committed == 0;
                    }
                    const auto paintStarted=std::chrono::steady_clock::now();
                    {
                        std::lock_guard<std::mutex> l(r.canvasMutex);
                        const bool firstOfPiece = restart && pose.index == job.start;
                        if (firstOfPiece && !first) {
                            // Leave genuinely uncovered columns (mask=0), never
                            // draw a fake edge or guess how much text was lost.
                            const auto box = r.canvas.bounds();
                            const cv::Vec3d centre = h * cv::Vec3d(f->width * .5, f->height * .5, 1);
                            double left = centre[0] / centre[2];
                            for (double y : {-.5, f->height - .5})
                                for (double x : {-.5, f->width - .5}) {
                                    const auto corner = h * cv::Vec3d(x, y, 1);
                                    left = std::min(left, corner[0] / corner[2]);
                                }
                            const double margin = std::max(8, ow / 10);
                            s->leftLimit = double(box.x) + box.width + margin;
                            s->offsetX = s->leftLimit + margin - left;
                            s->offsetY = box.y + box.height * .5 - centre[1] / centre[2];
                            r.canvas.resetLighting();
                        }
                        if (s->leftLimit) {
                            h = cv::Matx33d(1, 0, s->offsetX, 0, 1, s->offsetY, 0, 0, 1) * h;
                            for (double y : {-.5, f->height - .5})
                                for (double x : {-.5, f->width - .5}) {
                                    const auto corner = h * cv::Vec3d(x, y, 1);
                                    if (!(corner[0] / corner[2] >= s->leftLimit - .5))
                                        throw std::runtime_error("geometry_unstable");
                                }
                        }
                        ok = r.canvas.draw(corrected, h, small, first || firstOfPiece, full ? &f->darkPaper : nullptr,
                                           field.rotated && r.config.uprightPaper,
                                           r.config.brightenPaper, r.config.linearEdgeLight,
                                           field.contact(),
                                           r.config.hybridMotion, r.config.enhancePrint);
                    }
                    if (ok) {
                        std::lock_guard<std::mutex> l(r.mutex);
                        if (!first && restart && pose.index == job.start)
                            ++r.count.segmentBreaks;
                        ++s->nextPaint;
                        ++r.count.committed;
                        r.count.suspectSeams = r.canvas.suspectSeams();
                        if (f->links && f->links->estimated)
                            ++r.count.estimatedGaps;
                        r.count.paintUs+=std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now()-paintStarted).count();
                        if (refined) ++r.count.poseRefined;
                        if (r.config.refineImagePoses) s->quality.rememberModel(pose.work);
                    }

                    if (!ok) {
                        s->broken = true;
                        stopCapture(s, *budget->reason() ? budget->reason() : "canvas_allocation_failed");
                        break;
                    }
                    emit(s, Event::Kind::Submitted, "", f, &h);
                    // The drawing is now durable in the in-memory canvas.
                    // Overlap users, if any, keep their own shared owner.
                    job.frames[pose.index - job.start].reset();
                }
            } catch (const MemoryError &e) {
                s->broken = true;
                stopCapture(s, e.reason);
            } catch (const std::bad_alloc &) {
                s->broken = true;
                stopCapture(s, "render_memory_allocation_failed");
            } catch (const std::exception &e) {
                s->broken = true;
                {
                    std::lock_guard<std::mutex> l(r.mutex);
                    if (r.failure.empty()) r.failure = e.what();
                }
                // A rejected metric/window solve must seal capture as well as
                // retain its unpainted owners. Do not leave hardware collecting
                // forever while the render lane has already stopped.
                const bool rejected = std::strcmp(e.what(), "geometry_unstable") == 0 ||
                                      std::strcmp(e.what(), "invalid_network_geometry") == 0;
                stopCapture(s, rejected ? "geometry_unstable" : "geometry_processing_failed", true);
            }
            if (render.unresolved && !s->firstBreak)
                s->firstBreak = render.unresolved;
            if (s->broken)
                for (auto &f : job.frames)
                    retain(s, f);
            emit(s, Event::Kind::Preview);
            if (job.last) {
                // Keep the existing eight thumbnails/poses until this scan
                // retires, including visually suspect but numerically valid
                // results. Post-capture inspection must not require pausing
                // a live worker or retaining any additional source frames.
                s->quality.finish();
                s->metric.clear();
                correctedPages.clear();
                // Losslessly compact the retained image once, off capture/UI.
                {
                    std::lock_guard<std::mutex> lock(r.canvasMutex);
                    if (r.config.uprightPaper || r.config.wholePaper)
                        r.canvas.finishEdges();
                    r.canvas.compact();
                }
                bool capacity;
                const char *capacityReason;
                {
                    std::lock_guard<std::mutex> g(mutex);
                    capacity = s->capacity;
                    capacityReason = s->capacityReason;
                }
                {
                    std::lock_guard<std::mutex> l(r.mutex);
                    // Use only a consecutive short suffix after a valid scan.
                    // Interior gaps and real acquisition errors retain their
                    // own diagnostics even if the pen subsequently left paper.
                    if (!capacity && !s->broken && s->firstBreak && r.count.committed >= 3) {
                        size_t tail = 0;
                        for (auto it = r.unlocated.rbegin(); it != r.unlocated.rend() && tail <= 8; ++it) {
                            if ((*it)->index + tail + 1 != r.count.selected)
                                break;
                            ++tail;
                        }
                        r.count.possiblePaperExit = tail >= 2 && tail <= 8 &&
                            std::all_of(r.unlocated.end() - tail, r.unlocated.end(),
                                        [](const FramePtr &f) { return darkUnprintedEdge(f->raw()); });
                    }
                    if (capacity && r.failure.empty() && capacityReason)
                        r.failure = capacityReason;
                    if (s->firstBreak && r.failure.empty())
                        r.failure = s->firstBreak;
                    r.state = capacity ? Status::CapacityStopped
                                       : (r.count.selected == 0
                                              ? Status::Empty
                                              : (!s->broken && !s->firstBreak ? Status::Complete
                                                            : (r.count.committed
                                                                   ? Status::Segmented
                                                                   : Status::LocalizationFailed)));
                }
                // Gain/calibration and frame pages are no longer needed once
                // all queued jobs for this scan have drained.
                r.rawGain.clear();
                r.config.calibration.reset();
                emit(s, Event::Kind::Finished);
            }
            // Drop job/result/frame owners before advertising quiescence.
            // A waiter may release its last Result immediately after Finished.
            s.reset();
            render = Render{};
            {
                std::lock_guard<std::mutex> l(mutex);
                renderBusy = false;
                cv.notify_all();
            }
        }
    }
    void stop() {
        {
            std::lock_guard<std::mutex> l(mutex);
            if (stopping)
                return;
            stopping = true;
            capturing = 0;
            for (auto &e : scans)
                e.second->sealed = true;
            cv.notify_all();
        }
        if (preThread.joinable())
            preThread.join();
        if (npuThread.joinable())
            npuThread.join();
        if (renderThread.joinable())
            renderThread.join();
    }
};

Engine::Engine(std::unique_ptr<Inference> i, Limits l)
    : p_(std::make_unique<Impl>(std::move(i), l)) {}
Engine::Engine(ImageOnly, Limits l) : p_(std::make_unique<Impl>(nullptr, l, true)) {}
Engine::~Engine() = default;
Code Engine::prepareModel() {
    std::lock_guard<std::mutex> lock(p_->mutex);
    if (p_->stopping) return Code::Closed;
    if (p_->preparation.state == ModelState::Preparing ||
        p_->preparation.state == ModelState::Ready) return Code::Ok;
    if (!p_->idleLocked()) return Code::Busy;
    p_->preparation = {ModelState::Preparing, {}, 0};
    p_->prepareRequested = true;
    p_->cv.notify_all();
    return Code::Ok;
}
ModelPreparation Engine::modelPreparation() const {
    std::lock_guard<std::mutex> lock(p_->mutex);
    return p_->preparation;
}
BeginResult Engine::beginScan(const Config &c, Callbacks cb) {
    if ((c.liftDarkPaper && c.normalizeDimPaper) || (c.refineImagePoses && c.metricPaperMotion) ||
        (!p_->inference && !c.hybridMotion) ||
        (c.hybridMotion && (!c.metricPaperMotion || (c.rotation != Rotation::None &&
                                                     (p_->inference || c.fullField() ||
                                                      c.rotation != Rotation::CounterClockwise90)))) ||
        int(c.rotation) < 0 || int(c.rotation) > 3 || c.width < 2 || c.height < 2 ||
        std::size_t(c.width) * c.height > 1024 * 1024)
        return {Code::InvalidArgument, 0};
    if ((c.brightenPaper || c.linearEdgeLight) && (!c.uprightPaper || c.rotation != Rotation::CounterClockwise90))
        return {Code::InvalidArgument, 0};
    if (c.uprightPaper && (!c.hybridMotion || c.fullField() ||
        (c.rotation != Rotation::CounterClockwise90 &&
         (p_->inference || c.rotation != Rotation::None || c.height <= c.width))))
        return {Code::InvalidArgument, 0};
    if (c.wholePaper && (c.networkWidth || !c.hybridMotion || c.rotation != Rotation::None ||
                         int64_t(c.width) * 3 != int64_t(c.height) * 4))
        return {Code::InvalidArgument, 0};
    if ((c.networkWidth || c.networkHeight || c.networkX || c.networkY) &&
        (!c.hybridMotion || int64_t(c.width) * 3 != int64_t(c.height) * 4 ||
         int64_t(c.networkWidth) * 9 != int64_t(c.networkHeight) * 5 || c.networkWidth < 2 ||
         c.networkHeight < 2 || c.networkX < 0 || c.networkY < 0 ||
         c.networkX > c.width - c.networkWidth || c.networkY > c.height - c.networkHeight))
        return {Code::InvalidArgument, 0};
    auto k = c.calibration;
    if (!k || k->version.empty() || k->sensorWidth != c.width || k->sensorHeight != c.height ||
        k->rotation != c.rotation)
        return {Code::MissingCalibration, 0};
    for (float v : k->gain)
        if (!std::isfinite(v) || v < .8f || v > 1.4f)
            return {Code::MissingCalibration, 0};
    std::lock_guard<std::mutex> l(p_->mutex);
    auto b = p_->budget;
    if (p_->stopping) return {Code::Closed, 0};
    if (p_->blocked && b->frameCount == 0 && b->canvas == 0) p_->blocked = false;
    if (p_->capturing || p_->blocked || b->sessions >= b->limits.maxSessions ||
        p_->preparation.state == ModelState::Preparing)
        return {Code::Busy, 0};
    const auto reserve = sizeof(Calibration) + sizeof(Result::Impl);
    std::lock_guard<std::recursive_mutex> admission(b->admission);
    // The full-field renderer uses its per-frame LUT, never a gain plane.
    const auto gainBytes = c.fullField() ? 0 : std::size_t(c.width) * c.height * sizeof(float);
    const auto why = b->reason(reserve + gainBytes);
    if (*why) return {Code::Busy, 0, why};
    try {
        auto r = std::make_shared<Result::Impl>(b);
        r->reservation = reserve;
        b->other += reserve;
        r->config = c;
        r->config.calibration = std::make_shared<const Calibration>(*k);
        r->unlocated.reserve(32);
        if (gainBytes) {
            int ow = c.width, oh = c.height;
            if (c.rotation == Rotation::Clockwise90 || c.rotation == Rotation::CounterClockwise90)
                std::swap(ow, oh);
            r->rawGain.allocate(gainBytes, b, b->other);
            cv::Mat g(288, 160, CV_32F, const_cast<float *>(k->gain.data()));
            cv::Mat raw(c.height, c.width, CV_32F, r->rawGain.bytes());
            if (c.rotation == Rotation::None) {
                cv::resize(g, raw, {ow, oh});
            } else {
                Pages scaled;
                scaled.allocate(std::size_t(c.width) * c.height * sizeof(float), b, b->other);
                cv::Mat up(oh, ow, CV_32F, scaled.bytes());
                cv::resize(g, up, {ow, oh});
                cv::rotate(up, raw,
                           c.rotation == Rotation::Clockwise90 ? cv::ROTATE_90_COUNTERCLOCKWISE
                           : c.rotation == Rotation::HalfTurn  ? cv::ROTATE_180
                                                               : cv::ROTATE_90_CLOCKWISE);
            }
        }
        auto s = std::make_shared<Impl::Scan>();
        s->neutralGain = c.uprightPaper && c.rotation == Rotation::None &&
                         std::all_of(k->gain.begin(), k->gain.end(), [](float v) { return v == 1.f; });
        s->id = p_->next++;
        r->scan = s->id;
        s->cb = std::move(cb);
        s->result = std::move(r);
        p_->scans.emplace(s->id, s);
        p_->rawPeak = p_->selectedPeak = p_->queuedPeak = 0;
        b->framePeak = b->frames.load(); b->canvasPeak = b->canvas.load();
        p_->capturing = s->id;
        p_->warmRequested = bool(p_->inference);
        p_->cv.notify_all();
        return {Code::Ok, s->id};
    } catch (const MemoryError &e) {
        return {Code::Busy, 0, e.reason};
    } catch (const std::bad_alloc &) {
        return {Code::Busy, 0, "memory_allocation_failed"};
    }
}
PushResult Engine::pushFrame(ScanId id, const std::uint8_t *y, int w, int h, std::size_t stride,
                             std::uint64_t seq, std::int64_t ts) {
    std::shared_ptr<Impl::Scan> s;
    {
        std::lock_guard<std::mutex> l(p_->mutex);
        auto it = p_->scans.find(id);
        if (it == p_->scans.end()) return {Code::NotFound, false};
        s = it->second;
        if (!y || w != s->result->config.width || h != s->result->config.height ||
            stride < std::size_t(w) || stride > std::size_t(-1) / std::size_t(h))
            return {Code::InvalidArgument, false};
        if (s->sealed || p_->stopping)
            return {s->capacity || s->localizationStop ? Code::StopCapture : Code::Closed, false,
                    s->localizationStop ? s->localizationStop : (s->capacityReason ? s->capacityReason : "")};
    }
    try {
        // One copy from the camera; the same page owner reaches the renderer.
        // Allocation/copy never holds the engine queue mutex.
        auto b = p_->budget;
        auto f = std::make_shared<Frame>();
        f->width = w; f->height = h; f->sequence = seq; f->timestamp = ts;
        const auto &c = s->result->config;
        f->rotation = c.rotation;
        f->wholePaper = c.wholePaper;
        if (c.networkWidth)
            f->modelField = {c.networkX, c.networkY, c.networkWidth, c.networkHeight};
        f->storage.allocate(std::size_t(w) * h, b, b->frames);
        f->budget = b; ++b->frameCount;
        for (int row = 0; row < h; ++row)
            std::memcpy(f->y() + std::size_t(row) * w, y + std::size_t(row) * stride, w);
        std::lock_guard<std::mutex> l(p_->mutex);
        if (s->sealed || p_->stopping)
            return {s->capacity || s->localizationStop ? Code::StopCapture : Code::Closed, false,
                    s->localizationStop ? s->localizationStop : (s->capacityReason ? s->capacityReason : "")};
        s->raw.push_back(std::move(f));
        p_->rawPeak = std::max(p_->rawPeak, s->raw.size());
        p_->queuedPeak = std::max(p_->queuedPeak, s->raw.size() + s->prepared.size());
        { std::lock_guard<std::mutex> r(s->result->mutex); ++s->result->count.received; }
        p_->cv.notify_all();
        return {Code::Ok, true};
    } catch (const MemoryError &e) {
        p_->stopCapture(s, e.reason, true);
        return {Code::StopCapture, false, e.reason};
    } catch (const std::bad_alloc &) {
        p_->stopCapture(s, "memory_allocation_failed", true);
        return {Code::StopCapture, false, "memory_allocation_failed"};
    }
}

Code Engine::endScan(ScanId id) {
    std::lock_guard<std::mutex> l(p_->mutex);
    auto it = p_->scans.find(id);
    if (it == p_->scans.end())
        return Code::NotFound;
    {
        auto &r = *it->second->result;
        std::lock_guard<std::mutex> guard(r.mutex);
        r.count.pendingAtSeal = r.count.received - r.count.filtered - r.count.committed -
                                r.count.unlocated;
    }
    it->second->sealed = true;
    if (p_->capturing == id)
        p_->capturing = 0;
    p_->cv.notify_all();
    return Code::Ok;
}
Code Engine::cancelScan(ScanId id) {
    std::deque<FramePtr> raw, prepared, window;
    {
        std::lock_guard<std::mutex> lock(p_->mutex);
        const auto it = p_->scans.find(id);
        if (it == p_->scans.end()) return Code::NotFound;
        const auto &s = it->second;
        s->cancelled = true; s->broken = true; s->sealed = true;
        raw.swap(s->raw); prepared.swap(s->prepared); window.swap(s->window);
        if (p_->capturing == id) p_->capturing = 0;
        p_->cv.notify_all();
    }
    return Code::Ok;
}
Code Engine::query(ScanId id, Status &state, Counts &counts) const {
    auto result = this->result(id);
    if (result) {
        state = result->status();
        counts = result->counts();
        return Code::Ok;
    }
    std::lock_guard<std::mutex> l(p_->mutex);
    auto it = p_->scans.find(id);
    if (it == p_->scans.end())
        return Code::NotFound;
    std::lock_guard<std::mutex> r(it->second->result->mutex);
    state = it->second->result->state;
    counts = it->second->result->count;
    counts.pending = counts.received - counts.filtered - counts.committed - counts.unlocated;
    return Code::Ok;
}
ResultHandle Engine::preview(ScanId id) const {
    std::lock_guard<std::mutex> l(p_->mutex);
    auto it = p_->scans.find(id);
    return it == p_->scans.end() ? ResultHandle{}
                                 : std::shared_ptr<const Result>(new Result(it->second->result));
}
ResultHandle Engine::result(ScanId id) const {
    std::lock_guard<std::mutex> l(p_->mutex);
    auto it = p_->scans.find(id);
    if (it == p_->scans.end())
        return {};
    std::lock_guard<std::mutex> r(it->second->result->mutex);
    if (it->second->result->state == Status::Processing)
        return {};
    return std::shared_ptr<const Result>(new Result(it->second->result));
}
ResultHandle Engine::wait(ScanId id) {
    std::unique_lock<std::mutex> l(p_->mutex);
    p_->cv.wait(l, [&] {
        auto it = p_->scans.find(id);
        if (it == p_->scans.end())
            return true;
        std::lock_guard<std::mutex> r(it->second->result->mutex);
        return it->second->result->state != Status::Processing;
    });
    auto it = p_->scans.find(id);
    return it == p_->scans.end() ? ResultHandle{}
                                 : std::shared_ptr<const Result>(new Result(it->second->result));
}
Code Engine::releaseResult(ResultHandle &h) {
    if (!h)
        return Code::InvalidArgument;
    auto code = releaseResult(h->scanId());
    if (code == Code::Ok || code == Code::NotFound)
        h.reset();
    return code;
}
Code Engine::releaseResult(ScanId id) {
    std::shared_ptr<Impl::Scan> old;
    {
        std::lock_guard<std::mutex> l(p_->mutex);
        auto it = p_->scans.find(id);
        if (it == p_->scans.end())
            return Code::NotFound;
        {
            std::lock_guard<std::mutex> r(it->second->result->mutex);
            if (it->second->result->state == Status::Processing)
                return Code::NotReady;
        }
        old = std::move(it->second);
        p_->scans.erase(it);
        p_->cv.notify_all();
    }
    old.reset();
    return Code::Ok;
}
Metrics Engine::metrics() const {
    auto b = p_->budget;
    std::size_t swap = 0;
    auto mem = rss(&swap);
    Metrics m;
    m.swapBytes = swap;
    m.frameBytes = b->frames; m.canvasBytes = b->canvas; m.managedBytes = b->total();
    m.residentBytes = mem.first; m.peakResidentBytes = mem.second;
    m.frames = b->frameCount; m.sessions = b->sessions; m.modelLoaded = b->loaded;
    m.systemAvailableBytes = b->available; m.systemReserveBytes = b->reserve;
    m.peakFrameBytes = b->framePeak; m.peakCanvasBytes = b->canvasPeak;
    m.memoryReason = b->reason();
    std::lock_guard<std::mutex> lock(p_->mutex);
    for (const auto &entry : p_->scans) {
        m.rawQueued += entry.second->raw.size(); m.selectedQueued += entry.second->prepared.size();
    }
    m.rawPeak = p_->rawPeak; m.selectedPeak = p_->selectedPeak; m.queuedPeak = p_->queuedPeak;
    return m;
}
void Engine::checkResources() {
    const auto why = p_->budget->reason();
    if (!*why) return;
    std::shared_ptr<Impl::Scan> scan;
    { std::lock_guard<std::mutex> lock(p_->mutex);
      if (p_->capturing) scan = p_->scans.at(p_->capturing); }
    if (scan) p_->stopCapture(scan, why, true);
}
bool Engine::reclaimIdle() {
    std::lock_guard<std::mutex> lock(p_->mutex);
    if (!p_->idleLocked()) return false;
#if defined(__GLIBC__)
    malloc_trim(0);
#endif
    return true;
}
void Engine::shutdown() {
    p_->stop();
}
} // namespace pen::stream
