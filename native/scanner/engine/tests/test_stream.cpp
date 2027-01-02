#include "internal.hpp"
#include "image_motion.hpp"
#include "pen_stream/stream.hpp"
#include <opencv2/imgproc.hpp>
#include <atomic>
#include <cmath>
#include <iostream>
#include <fstream>
#include <set>
#include <stdexcept>
#include <thread>
using namespace pen::stream;
static void require(bool b, const char *s) {
    if (!b)
        throw std::runtime_error(s);
}
struct Probe {
    std::atomic<unsigned> calls{0}, opens{0}, closes{0};
    unsigned delay = 0;
    bool fail = false;
    bool emptyFailure = false;
    int expectedPaper = -1;
    std::atomic<bool> featureAdmission{false};
    bool checkFeatureOverlap = false;
};
class Fake final : public Inference {
    std::shared_ptr<Probe> p;

  public:
    explicit Fake(std::shared_ptr<Probe> q) : p(q) {}
    void open() override {
        ++p->opens;
    }
    void close() noexcept override {
        ++p->closes;
    }
    std::size_t managedBytes() const noexcept override {
        return 0;
    }
    InferenceTiming timing() const noexcept override { return {3,5,7}; }
    void infer(const NetworkBatch &b, Heads &h) override {
        ++p->calls;
        if(p->checkFeatureOverlap) {
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
            while(!p->featureAdmission&&std::chrono::steady_clock::now()<deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            require(p->featureAdmission,"paper preparation must start while inference is active");
        }
        if(p->expectedPaper>=0)for(unsigned i=0;i<b.validCount;++i)
            require(b.gray[i]&&b.gray[i][0]==p->expectedPaper,"normalized paper reaches model");
        if (p->delay)
            std::this_thread::sleep_for(std::chrono::milliseconds(p->delay));
        if (p->fail)
            throw std::runtime_error(p->emptyFailure ? "" : "injected_npu_failure");
        require(b.validCount > 1 && b.validCount <= 32, "valid count");
        for (unsigned i = 0; i < b.validCount; ++i)
            require(b.gray[i], "frame view alive");
        const unsigned bins[9] = {384, 384, 512, 512, 512, 512, 512, 512, 1};
        for (unsigned k = 0; k < 9; ++k) {
            h[k].assign(32 * bins[k], -80);
            for (unsigned t = 0; t < 32; ++t) {
                unsigned at = bins[k] / 2;
                if (k == 0)
                    at += 2;
                h[k][t * bins[k] + at] = 0;
            }
        }
    }
};
static Config config(int w = 64, int h = 48) {
    Config c;
    c.width = w;
    c.height = h;
    c.rotation = Rotation::None;
    c.diagnosticAcceptAll = true;
    auto k = std::make_shared<Calibration>();
    k->version = "synthetic-constant";
    k->sensorWidth = w;
    k->sensorHeight = h;
    k->rotation = c.rotation;
    k->gain.fill(1);
    c.calibration = k;
    return c;
}
static std::vector<std::uint8_t> image(const Config &c) {
    std::vector<std::uint8_t> v(c.width * c.height, 210);
    for (int y = 10; y < c.height - 10; ++y)
        for (int x = 8; x < c.width - 8; ++x)
            if ((x + y) % 11 < 3)
                v[y * c.width + x] = 30;
    return v;
}
static void boundaries(bool metric = false) {
    for (unsigned n = 0; n <= 96; ++n) {
        if (metric && n!=0 && n!=1 && n!=2 && n!=8 && n!=24 && n!=25 && n!=32 &&
            n!=33 && n!=48 && n!=56 && n!=57 && n!=64 && n!=70) continue;
        auto probe = std::make_shared<Probe>();
        Engine e(std::make_unique<Fake>(probe));
        auto c = config();
        c.metricPaperMotion = metric;
        auto im = image(c);
        std::vector<std::uint64_t> commits;
        auto s = e.beginScan(c, {[&](const Event &v) {
                                 if (v.kind == Event::Kind::Submitted)
                                     commits.push_back(v.selectedIndex);
                             }});
        require(s.code == Code::Ok, "begin");
        for (unsigned i = 0; i < n; ++i) {
            auto p = e.pushFrame(s.scan, im.data(), c.width, c.height, c.width, 100 + i, i * 10540);
            require(p.accepted, "boundary push");
        }
        e.endScan(s.scan);
        auto r = e.wait(s.scan);
        require(r && r->status() == (n ? Status::Complete : Status::Empty), "boundary status");
        auto count = r->counts();
        require(count.received == n && count.selected == n && count.committed == n &&
                    !count.pending && !count.unlocated,
                "boundary accounting");
        require(commits.size() == n, "commit event count");
        for (unsigned i = 0; i < n; ++i)
            require(commits[i] == i, "commit exactly once ordered");
        unsigned expected = n <= 1 ? 0 : (n <= 32 ? 1 : 1 + (n - 32 + 23) / 24);
        require(probe->calls == expected, "no redundant overlap inference");
        require(count.modelInputUs==expected*3 && count.modelRunUs==expected*5 &&
                count.modelOutputUs==expected*7,"backend timing split counts only actual scan batches");
        if(n) {
            std::uint8_t pixels[16],mask[16];const auto reads=r->counts().previewReads;
            require(r->readPreview(4,4,pixels,mask,16)==Code::Ok,"preview remains readable");
            require(r->counts().previewReads==reads+1,"preview accounting follows completed reads");
        }
        if (n == 1) {
            auto b = r->bounds();
            require(b.width == c.width && b.height == c.height, "single full view");
            std::vector<std::uint8_t> g(b.width), m(b.width);
            for (int y = 0; y < b.height; ++y) {
                require(r->readRow(y, g.data(), m.data(), m.size()) == Code::Ok, "row");
                for (auto mask : m)
                    require(mask == 255, "single complete mask");
            }
        }
        e.releaseResult(s.scan);
        r.reset();
        e.shutdown();
        require(e.metrics().frames == 0 && e.metrics().sessions == 0,
                "prompt frame/session cleanup");
    }
}
static void coordinate() {
    for (auto r : {Rotation::None, Rotation::Clockwise90, Rotation::HalfTurn,
                   Rotation::CounterClockwise90}) {
        int w = 496, h = 360, ow = w, oh = h;
        if (r == Rotation::Clockwise90 || r == Rotation::CounterClockwise90)
            std::swap(ow, oh);
        auto S = rawToWork(w, h, r), R = rawToWork(w, h, r, ow, oh);
        double sx = double(ow) / 160, sy = double(oh) / 288;
        cv::Matx33d D(sx, 0, (sx - 1) * .5, 0, sy, (sy - 1) * .5, 0, 0, 1);
        auto H = D * S;
        for (int y = 0; y < h; y += 29)
            for (int x = 0; x < w; x += 31) {
                auto a = H * cv::Vec3d(x, y, 1), b = R * cv::Vec3d(x, y, 1);
                require(cv::norm(a - b) < 1e-9, "coordinate round trip < 1px");
            }
    }
    WindowGeometry g;
    std::vector<pen::y07::DecodedFrame> f(32);
    for (auto &v : f) {
        v.dx = 2;
        v.dy = 0;
    }
    f[0].dx = 0;
    auto first = g.consume(0, f, 32, false);
    auto firstPending = g.pending();
    auto samePending = g.pending();
    require(firstPending.size()==8 && samePending.size()==8,"pending tail is read only");
    auto next = g.consume(24, f, 32, false);
    for(unsigned k=0;k<8;++k)
        require(cv::norm(cv::Mat(firstPending[k].work),cv::Mat(next[k].work),cv::NORM_INF)==0,
                "pending tail equals earlier-priority next overlap");
    auto lastPending = g.pending();
    auto tail = g.flush();
    for(unsigned k=0;k<8;++k)
        require(cv::norm(cv::Mat(lastPending[k].work),cv::Mat(tail[k].work),cv::NORM_INF)==0,
                "pending tail equals flush");
    require(g.pending().empty(),"flush retires tail");
    require(first.size() == 24 && next.size() == 24 && tail.size() == 8, "window output counts");
    require(std::abs(next[0].work(0, 2) - 96) < 1e-4, "overlap boundary accumulated once");
    require(std::abs(tail.back().work(0, 2) - 220) < 1e-4, "tail coordinate");
}
static void pressure() {
    std::atomic<std::size_t> available{32 * MiB};
    Limits limits;
    limits.memoryProbe = [&] { return SystemMemory{1024 * MiB, available.load(), true}; };
    auto probe = std::make_shared<Probe>(); probe->delay = 20;
    Engine engine(std::make_unique<Fake>(probe), limits);
    auto c = config(496, 360); auto pixels = image(c);
    require(engine.beginScan(c).code == Code::Busy, "low system memory rejects begin");
    available = 64 * MiB;
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    auto started = engine.beginScan(c); require(started.code == Code::Ok, "memory recovers");
    unsigned accepted = 0; bool stopped = false;
    for (unsigned i = 0; i < 2000; ++i) {
        const auto pushed = engine.pushFrame(started.scan, pixels.data(), c.width, c.height, c.width, i, i);
        accepted += pushed.accepted;
        if (pushed.code == Code::StopCapture) { stopped = true; break; }
    }
    require(stopped && accepted > 0, "all-memory backlog stops at dynamic reservation");
    require(!engine.pushFrame(started.scan, pixels.data(), c.width, c.height, c.width, 99999, 99999).accepted,
            "stopped ingress refuses new frames");
    engine.endScan(started.scan); auto result = engine.wait(started.scan);
    const auto count = result->counts();
    require(result->status() == Status::CapacityStopped, "pressure never reported complete");
    require(count.received == accepted && count.committed + count.unlocated == accepted,
            "every accepted frame survives pressure drain");
    require(engine.beginScan(c).code == Code::Busy, "unreleased result counts");
    engine.releaseResult(result);
    available = 512 * MiB;
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    auto next = engine.beginScan(c); require(next.code == Code::Ok, "next scan recovers");
    engine.endScan(next.scan); engine.wait(next.scan); engine.releaseResult(next.scan);
    engine.shutdown(); require(!engine.metrics().frames, "pressure cleanup");
}
static void residentModel() {
    auto probe = std::make_shared<Probe>();
    Limits limits;
    limits.idleModelMs = 0;
    Engine engine(std::make_unique<Fake>(probe), limits);
    auto c = config();
    auto pixels = image(c);
    for (unsigned scan = 0; scan < 3; ++scan) {
        auto started = engine.beginScan(c);
        require(started.code == Code::Ok, "resident begin");
        for (unsigned frame = 0; frame < 33; ++frame)
            require(engine.pushFrame(started.scan, pixels.data(), c.width, c.height,
                                     c.width, frame, frame).accepted, "resident push");
        engine.endScan(started.scan);
        auto result = engine.wait(started.scan);
        require(result->counts().committed == 33, "resident result");
        engine.releaseResult(result);
        engine.releaseResult(started.scan);
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
        require(engine.metrics().modelLoaded && probe->opens == 1 && probe->closes == 0,
                "idle and session release retain one model context");
    }
    engine.shutdown();
    require(!engine.metrics().modelLoaded && probe->closes == 1,
            "shutdown releases resident model");
}
static ModelPreparation prepared(Engine &engine) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    for (;;) {
        auto state = engine.modelPreparation();
        if (state.state != ModelState::Preparing) return state;
        require(std::chrono::steady_clock::now() < deadline, "preparation bounded");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}
static void preparation() {
    auto probe = std::make_shared<Probe>();
    probe->delay = 50;
    Limits limits;
    require(limits.idleModelMs == 0, "healthy model residency is the default");
    Engine engine(std::make_unique<Fake>(probe), limits);
    require(engine.modelPreparation().state == ModelState::Cold, "initially cold");
    require(engine.prepareModel() == Code::Ok, "request warmup");
    require(engine.beginScan(config()).code == Code::Busy, "cannot capture during warmup");
    for (int i = 0; i < 10; ++i)
        require(engine.prepareModel() == Code::Ok, "duplicate request is coalesced");
    auto warm = prepared(engine);
    require(warm.state == ModelState::Ready && warm.error.empty() && warm.elapsedUs > 0,
            "real warmup acknowledged");
    require(probe->opens == 1 && probe->calls == 1 && probe->closes == 0,
            "warmup uses exactly one resident context and one batch");
    require(engine.metrics().sessions == 0 && engine.metrics().frames == 0,
            "preparation creates no scan or source frames");
    require(engine.prepareModel() == Code::Ok && probe->calls == 1, "ready warmup is reused");
    auto start = engine.beginScan(config());
    require(start.code == Code::Ok, "begin after warmup");
    engine.endScan(start.scan);
    auto empty = engine.wait(start.scan);
    require(empty->counts().inferenceBatches == 0 && probe->calls == 1,
            "synthetic warmup does not enter scan counters");
    engine.releaseResult(empty); engine.releaseResult(start.scan);
    engine.shutdown();
    require(engine.prepareModel() == Code::Closed && probe->closes == 1, "shutdown joins warmup");

    auto failing = std::make_shared<Probe>(); failing->fail = true;
    Engine retry(std::make_unique<Fake>(failing), limits);
    require(retry.prepareModel() == Code::Ok, "request failing warmup");
    auto failure = prepared(retry);
    require(failure.state == ModelState::Failed && failure.error == "injected_npu_failure" &&
            !retry.metrics().modelLoaded, "failure is visible before capture");
    failing->emptyFailure = true;
    require(retry.prepareModel() == Code::Ok, "request empty-error preparation");
    failure = prepared(retry);
    require(failure.state == ModelState::Failed && failure.error == "model_preparation_failed",
            "empty exception text must not masquerade as ready");
    failing->fail = false;
    require(retry.prepareModel() == Code::Ok && prepared(retry).state == ModelState::Ready,
            "explicit rearm retries failed preparation");
    retry.shutdown();

    auto slow = std::make_shared<Probe>(); slow->delay = 30;
    Engine closing(std::make_unique<Fake>(slow), limits);
    require(closing.prepareModel() == Code::Ok, "prepare before shutdown");
    closing.shutdown();
    require(!closing.metrics().modelLoaded, "shutdown during preparation leaves no model");
}
static void sessionsAndFailure() {
    auto p = std::make_shared<Probe>();
    p->delay = 5;
    Limits l;
    l.idleModelMs = 30;
    Engine e(std::make_unique<Fake>(p), l);
    auto c = config();
    auto im = image(c);
    Config bad = c;
    bad.calibration.reset();
    require(e.beginScan(bad).code == Code::MissingCalibration, "calibration required");
    std::array<ScanId, 4> ids;
    for (auto &id : ids) {
        auto b = e.beginScan(c);
        id = b.scan;
        require(b.code == Code::Ok, "queued begin");
        require(e.beginScan(c).code == Code::Busy, "one acquisition");
        for (unsigned j = 0; j < 33; ++j)
            require(e.pushFrame(id, im.data(), c.width, c.height, c.width, j, j).accepted,
                    "queued push");
        e.endScan(id);
    }
    require(e.beginScan(c).code == Code::Busy, "four session cap");
    for (auto id : ids) {
        auto r = e.wait(id);
        require(r->counts().committed == 33, "sessions independent");
        e.releaseResult(id);
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    require(!e.metrics().modelLoaded, "idle context freed");
    e.shutdown();
    auto fail = std::make_shared<Probe>();
    fail->fail = true;
    Engine f(std::make_unique<Fake>(fail));
    auto b = f.beginScan(c);
    unsigned accepted = 0;
    for (unsigned j = 0; j < 65; ++j) {
        if (!f.pushFrame(b.scan, im.data(), c.width, c.height, c.width, j, j).accepted) break;
        ++accepted;
    }
    f.endScan(b.scan);
    auto r = f.wait(b.scan);
    require(r->status() == Status::LocalizationFailed && r->unlocatedCount() == accepted && accepted >= 32,
            "failure retains source views");
    for (unsigned i = 0; i < accepted; ++i)
        require(r->unlocatedFrame(i).sequence == i, "retained source identity");
    f.releaseResult(b.scan);
    f.shutdown();
    require(f.metrics().frames == accepted, "external result survives shutdown");
    r.reset();
    require(!f.metrics().frames, "external release frees frames");
}
static void canvasAndCopies() {
    Limits limits;
    std::atomic<Budget *> tracked{nullptr};
    limits.memoryProbe = [&] {
        auto b = tracked.load(); const auto used = b ? b->total() : 0;
        return SystemMemory{640 * MiB, 32 * MiB + (used < 240 * 1024 ? 240 * 1024 - used : 0), true};
    };
    auto b = std::make_shared<Budget>(limits); tracked = b.get();
    MemoryCanvas canvas(b);
    cv::Mat image(48, 64, CV_8UC1, cv::Scalar(137));
    auto identity = cv::Matx33d::eye();
    bool stopped = false;
    for (int i = 0; i < 200; ++i) {
        auto transform = identity;
        transform(0, 2) = i * 128;
        auto before = canvas.bounds();
        if (!canvas.draw(image, transform, identity, i == 0)) {
            require(canvas.bounds().width == before.width, "failed canvas commit is atomic");
            stopped = true;
            break;
        }
    }
    bool rejected = false;
    try {
        canvas.draw(image, cv::Matx33d(1, 0, 0, 0, 0, 1, 0, 0, 1), identity, false);
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    require(rejected, "singular homography rejected safely");
    require(stopped && b->canvas <= 240 * 1024, "lossless cold tiles obey global budget");
    auto bounds = canvas.bounds();
    std::vector<std::uint8_t> g(bounds.width), m(bounds.width);
    require(canvas.row(20, g.data(), m.data(), g.size()) == Code::Ok, "read compressed row");
    for (int x = 0; x < 64; ++x)
        require(m[x] == 255 && g[x] == 137, "lossless compressed pixels preserved");
    auto probe = std::make_shared<Probe>();
    probe->fail = true; probe->delay = 25;
    Limits small;
    Engine engine(std::make_unique<Fake>(probe), small);
    auto c = config();
    auto source = image.clone();
    auto scan = engine.beginScan(c);
    for (unsigned i = 0; i < 33; ++i) {
        source.setTo(137);
        require(engine.pushFrame(scan.scan, source.ptr<std::uint8_t>(), 64, 48, source.step, i, i)
                    .accepted,
                "copy source");
        source.setTo(10);
    }
    engine.endScan(scan.scan);
    auto result = engine.wait(scan.scan);
    require(result->unlocatedCount() == 33, "unrenderable retained");
    for (unsigned i = 0; i < 33; ++i)
        require(result->unlocatedFrame(i).y[0] == 137,
                "camera buffer returned independently of workers");
    engine.releaseResult(result);
    engine.shutdown();
    auto slow = std::make_shared<Probe>();
    slow->delay = 50;
    Limits high;
    std::atomic<std::size_t> freeMemory{512 * MiB};
    high.memoryProbe = [&] { return SystemMemory{1024 * MiB, freeMemory.load(), true}; };
    Engine e(std::make_unique<Fake>(slow), high);
    std::atomic<bool> called{false}, wrongThread{false};
    auto caller = std::this_thread::get_id();
    auto input = config();
    auto pixels = image;
    auto id = e.beginScan(input, {[&](const Event &v) {
                              if (v.kind == Event::Kind::StopRequested) {
                                  called = true;
                                  wrongThread = std::this_thread::get_id() == caller;
                              }
                          }});
    for (unsigned i = 0; i < 100; ++i) {
        auto r = e.pushFrame(id.scan, pixels.ptr<std::uint8_t>(), 64, 48, pixels.step, i, i);
        if (r.code == Code::StopCapture)
            break;
    }
    freeMemory = 0;
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    e.checkResources();
    e.endScan(id.scan);
    auto r = e.wait(id.scan);
    require(called && !wrongThread, "stop notification never runs in ingress callback");
    e.releaseResult(r);
    e.shutdown();
}
static void synchronousFacade() {
    auto probe = std::make_shared<Probe>();
    Engine engine(std::make_unique<Fake>(probe));
    SynchronousScan sync(engine);
    auto cfg = config();
    auto pixels = image(cfg);
    for (unsigned n : {0u, 1u, 33u}) {
        require(sync.beginScan(cfg).code == Code::Ok, "synchronous begin");
        for (unsigned i = 0; i < n; ++i)
            require(sync.pushFrame(pixels.data(), cfg.width, cfg.height, cfg.width, std::int64_t(i))
                        .accepted,
                    "synchronous push");
        auto result = sync.endScan();
        require(result && result->counts().committed == n, "synchronous end waits for drain");
        engine.releaseResult(result);
    }
    engine.shutdown();
}
static void dimWhitePaper() {
    {
        cv::Mat source(48,64,CV_8UC1),corrected(48,64,CV_8UC1),expected,actual;
        for(int y=0;y<source.rows;++y)for(int x=0;x<source.cols;++x)
            source.at<uint8_t>(y,x)=uint8_t((x*17+y*31)%256);
        penchat_scan::DarkPaperTone tone{64,220};const auto table=tone.lookupTable();
        tone.apply(source.ptr<uint8_t>(),corrected.ptr<uint8_t>(),48*64);
        resizeCamera(corrected,expected,80,144);resizeCameraTone(source,actual,80,144,table.data());
        require(cv::countNonZero(expected!=actual)==0,"fused thumbnail equals full-resolution tone before resize");
    }
    for(bool fail:{false,true}) {
        auto probe=std::make_shared<Probe>();probe->expectedPaper=220;probe->fail=fail;
        Engine engine(std::make_unique<Fake>(probe));
        auto c=config();c.normalizeDimPaper=true;
        auto pixels=image(c);for(auto &v:pixels)v=v==210?64:16;
        const auto original=pixels;
        auto scan=engine.beginScan(c);require(scan.code==Code::Ok,"dim paper begin");
        for(unsigned i=0;i<2;++i)
            require(engine.pushFrame(scan.scan,pixels.data(),c.width,c.height,c.width,i,i).accepted,"dim paper push");
        engine.endScan(scan.scan);auto result=engine.wait(scan.scan);
        require(pixels==original,"sensor input remains original");
        if(fail) {
            require(result->unlocatedCount()==2,"failed model retains original frames");
            const auto raw=result->unlocatedFrame(0);
            require(raw.y&&raw.y[0]==64,"unlocated source is not tone-mapped");
        } else {
            require(result->status()==Status::Complete&&result->counts().committed==2,"normalized render complete");
            const auto bounds=result->bounds();std::vector<uint8_t> row(bounds.width),mask(bounds.width);
            require(result->readRow(0,row.data(),mask.data(),row.size())==Code::Ok,"normalized row readable");
            unsigned white=0;for(size_t x=0;x<row.size();++x)if(mask[x]&&row[x]==220)++white;
            require(white>=unsigned(c.width/2),"same correction reaches full-resolution render");
        }
        engine.releaseResult(scan.scan);result.reset();engine.shutdown();
        require(!engine.metrics().frames,"tone processing releases frame owners");
    }
    Engine invalid(std::make_unique<Fake>(std::make_shared<Probe>()));
    auto c=config();c.normalizeDimPaper=c.liftDarkPaper=true;
    require(invalid.beginScan(c).code==Code::InvalidArgument,"ambiguous correction rejected");
}
static void motionEndpoints() {
    auto probe=std::make_shared<Probe>();Engine engine(std::make_unique<Fake>(probe));
    auto c=config(180,324);c.diagnosticAcceptAll=false;c.motionAwareSelection=true;
    cv::Mat scene(324,600,CV_8UC1,cv::Scalar(190));
    for(int row=0;row<3;++row)
        cv::putText(scene,row==0?"Cherry 123 ABC xyz":row==1?"Slow paper scanning":"Keep the final text",
            cv::Point(4,80+80*row),cv::FONT_HERSHEY_SIMPLEX,1.1,cv::Scalar(24),2,cv::LINE_AA);
    std::vector<uint64_t> selected;
    auto scan=engine.beginScan(c,{[&](const Event &e){if(e.kind==Event::Kind::Selected)selected.push_back(e.sequence);}});
    require(scan.code==Code::Ok,"motion scan begin");
    cv::RNG rng(17);
    for(unsigned i=0;i<120;++i) {
        auto pixels=scene(cv::Rect(i/3,0,180,324)).clone();
        for(int y=0;y<pixels.rows;++y)for(int x=0;x<pixels.cols;++x)
            pixels.at<uint8_t>(y,x)=uint8_t(std::clamp(int(pixels.at<uint8_t>(y,x))+rng.uniform(-7,8),0,255));
        require(engine.pushFrame(scan.scan,pixels.data,180,324,int(pixels.step),i,i).accepted,"motion frame admission");
    }
    cv::Mat blank(324,180,CV_8UC1,cv::Scalar(190));
    require(engine.pushFrame(scan.scan,blank.data,180,324,int(blank.step),120,120).accepted,"blank final source admitted");
    engine.endScan(scan.scan);auto result=engine.wait(scan.scan);const auto count=result->counts();
    require(result->status()==Status::Complete&&count.received==121,"motion scan complete");
    require(count.selected>1&&count.selected<60&&count.selected+count.filtered==count.received&&!count.pending,
        "redundant frames filtered before inference, accounting retained");
    require(selected.front()==0&&selected.back()==119,"first and final eligible source retained");
    for(unsigned i=0;i<2000&&!engine.reclaimIdle();++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    require(engine.reclaimIdle()&&!engine.metrics().frameBytes,
        "completed diagnostics retain no source-frame owners");
    engine.releaseResult(scan.scan);result.reset();engine.shutdown();
    require(!engine.metrics().frames&&!engine.metrics().sessions,"pending motion tail released");
}
static void paperPreparationOverlap() {
    for(unsigned mode=0;mode<4;++mode) {
        auto probe=std::make_shared<Probe>();probe->checkFeatureOverlap=true;probe->delay=80;
        probe->fail=mode==3;
        Limits limits;limits.allocationProbe=[&](size_t bytes) {
            if(bytes==24*MiB){probe->featureAdmission=true;return mode!=2;}
            return true;
        };
        Engine engine(std::make_unique<Fake>(probe),limits);
        auto c=config();c.metricPaperMotion=true;auto pixels=image(c);
        auto scan=engine.beginScan(c);require(scan.code==Code::Ok,"prefetch begin");
        const unsigned frames=mode?32:56;
        for(unsigned i=0;i<frames;++i)
            require(engine.pushFrame(scan.scan,pixels.data(),c.width,c.height,c.width,i,i).accepted,"prefetch input");
        if(mode==1) {
            const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
            while((!probe->calls||!probe->featureAdmission)&&std::chrono::steady_clock::now()<deadline)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            require(probe->calls&&probe->featureAdmission,"prefetch cancellation interleaving");
            require(engine.cancelScan(scan.scan)==Code::Ok,"prefetch cancel");
        } else engine.endScan(scan.scan);
        auto result=engine.wait(scan.scan);require(bool(result),"prefetch result");
        const auto count=result->counts();
        if(mode==0) {
            require(result->status()==Status::Complete&&count.committed==56,"prefetch drains accepted windows");
            require(count.posePreparedFrames==56&&count.inferenceBatches==2,"overlap prepared exactly once");
        } else if(mode==1) require(count.committed==0,"cancelled future cannot paint later");
        else if(mode==2) require(result->status()==Status::CapacityStopped&&count.unlocated==32,
                               "preparation admission failure retains original owners");
        else require(result->status()==Status::LocalizationFailed&&count.unlocated==32,
                     "model failure joins preparation and retains input");
        if(mode!=3)require(probe->opens==1&&!probe->closes&&engine.metrics().modelLoaded,
                           "CPU preparation/cancellation must keep healthy model");
        engine.releaseResult(scan.scan);result.reset();engine.shutdown();
        require(!engine.metrics().frames&&!engine.metrics().sessions,"prefetch future and frame lifetime");
    }
    // A sealed scan may still be preparing when a new scan begins. Its
    // frames/counters must remain scoped to the original scan identity.
    auto probe=std::make_shared<Probe>();probe->delay=20;
    Engine engine(std::make_unique<Fake>(probe));auto c=config();c.metricPaperMotion=true;
    auto pixels=image(c);std::vector<ScanId> ids;
    for(unsigned count:{56u,40u}) {
        auto scan=engine.beginScan(c);require(scan.code==Code::Ok,"queued preparation scan");
        ids.push_back(scan.scan);
        for(unsigned i=0;i<count;++i)require(engine.pushFrame(scan.scan,pixels.data(),c.width,c.height,c.width,i,i).accepted,"queued preparation frames");
        engine.endScan(scan.scan);
    }
    for(unsigned i=0;i<ids.size();++i) {
        auto result=engine.wait(ids[i]);const auto count=i?40u:56u;
        require(result->scanId()==ids[i]&&result->status()==Status::Complete&&
                result->counts().committed==count&&result->counts().posePreparedFrames==count,
                "preparation cannot leak between scan identities");
        engine.releaseResult(ids[i]);
    }
    engine.shutdown();require(!engine.metrics().frames&&!engine.metrics().sessions,"queued preparation shutdown");
}
// Actual production queues and window handoff. Fake replaces only RKNN.
static void fullPaper() {
    // A full paper field with a central auxiliary input. Borders outside it
    // must survive, and later views must not overwrite earlier ink.
    auto probe = std::make_shared<Probe>();
    Engine engine(std::make_unique<Fake>(probe));
    auto c = config(640, 480);
    c.metricPaperMotion = c.hybridMotion = true;
    c.networkX = 258;
    c.networkY = 70;
    c.networkWidth = 180;
    c.networkHeight = 324;
    auto bad = c;
    bad.networkX = 600;
    require(engine.beginScan(bad).code == Code::InvalidArgument, "field bounds");
    cv::Mat paper(480, 960, CV_8U, cv::Scalar(202));
    for (int y = 90; y < 400; y += 51)
        for (int x = 250; x < 830; x += 147)
            cv::putText(paper, std::to_string(x + y) + " text", {x, y}, 0, .75, cv::Scalar(18), 2);
    auto scan = engine.beginScan(c);
    require(scan.code == Code::Ok, "uncropped start");
    for (int i = 0; i < 33; ++i) {
        auto img = paper(cv::Rect(i * 9, 0, 640, 480)).clone();
        img.rowRange(0, 25).setTo(i ? 130 : 15);
        require(engine.pushFrame(scan.scan, img.data, 640, 480, img.step, i, 8333 * i).accepted,
                "full frame");
    }
    engine.endScan(scan.scan);
    auto result = engine.wait(scan.scan);
    auto b = result->bounds();
    require(result->counts().committed == 33 && b.width >= 910 && b.height >= 478,
            "uncropped coverage");
    std::vector<uint8_t> pixels(b.width), mask(b.width);
    require(result->readRow(12, pixels.data(), mask.data(), b.width) == Code::Ok, "top row");
    require(mask[500] && pixels[500] == 15 && mask[890] && pixels[890] > 100,
            "first observation owns overlap and later fills uncovered edge");
    engine.releaseResult(scan.scan);
    result.reset();
    engine.shutdown();
    require(!engine.metrics().frames, "full field release");
}
// Only the left/right bands and top/bottom margins have moving ink. The
// complete network input rectangle is blank in every single source frame.
static void edgeMotion() {
    auto probe = std::make_shared<Probe>();
    Engine engine(std::make_unique<Fake>(probe));
    auto c = config(640, 480);
    c.metricPaperMotion = c.hybridMotion = c.motionAwareSelection = c.normalizeDimPaper = true;
    c.diagnosticAcceptAll = false;
    c.networkX = 258;
    c.networkY = 70;
    c.networkWidth = 180;
    c.networkHeight = 324;
    cv::Mat page(480, 800, CV_8U, cv::Scalar(211));
    for (int y : {55, 140, 245, 368, 452}) {
        cv::putText(page, std::to_string(y), {94, y}, 0, 1.32, cv::Scalar(35), 4);
        cv::putText(page, std::to_string(y + 134), {545, y}, 0, 1.32, cv::Scalar(30), 4);
    }
    auto scan = engine.beginScan(c);
    require(scan.code == Code::Ok, "full motion start");
    for (int i = 0; i <= 20; i++) {
        cv::Mat pixels = page(cv::Rect(i * 4, 0, 640, 480));
        require(cv::countNonZero(pixels(cv::Rect(258, 70, 180, 324)) != 211) == 0,
                "nonblank test centre");
        require(engine.pushFrame(scan.scan, pixels.data, 640, 480, pixels.step, i, 8333 * i).accepted,
                "edge input");
    }
    engine.endScan(scan.scan);
    auto r = engine.wait(scan.scan);
    auto d = r->counts();
    auto bounds = r->bounds();
    std::cout << "edge track selected=" << d.selected << " size=" << bounds.width << "x"
              << bounds.height << " direct=" << d.imageWindows << " assisted=" << d.assistedWindows
              << " " << r->reason() << std::endl;
    require(r->status() == Status::Complete && d.selected >= 2 && d.selected < 10 &&
                d.committed == d.selected && d.imageWindows == 1 && !probe->calls,
            "motion outside network field was lost");
    require(std::abs(bounds.width - 720) <= 3 && std::abs(bounds.height - 480) <= 3,
            "full field motion applied at the wrong scale");
    engine.releaseResult(scan.scan);
    r.reset();
    engine.shutdown();
}

// Fallback is allowed only after ambiguous image evidence. Ensure the NPU sees
// the actual central rectangle, not a distorted copy of the whole sensor.
static void auxiliaryField() {
    auto probe = std::make_shared<Probe>();
    probe->expectedPaper = 171;
    Engine engine(std::make_unique<Fake>(probe));
    auto c = config(640, 480);
    c.metricPaperMotion = c.hybridMotion = true;
    c.networkX = 258;
    c.networkY = 70;
    c.networkWidth = 180;
    c.networkHeight = 324;
    auto scan = engine.beginScan(c);
    cv::Mat pixels(480, 640, CV_8U, cv::Scalar(194));
    pixels(cv::Rect(c.networkX, c.networkY, c.networkWidth, c.networkHeight)).setTo(171);
    for (int i = 0; i < 3; i++)
        require(engine.pushFrame(scan.scan, pixels.data, 640, 480, pixels.step, i, 8333 * i).accepted,
                "weak image");
    engine.endScan(scan.scan);
    auto r = engine.wait(scan.scan);
    require(r->counts().assistedWindows == 1 && r->counts().missingLinkWindows == 1 &&
                probe->calls == 1 && r->status() == Status::Complete,
            "ambiguous window did not use the model");
    engine.releaseResult(scan.scan);
    r.reset();
    engine.shutdown();

    Frame f;
    f.width = 640;
    f.height = 480;
    f.modelField = {258, 70, 180, 324};
    std::vector<pen::y07::DecodedFrame> prediction(32);
    prediction[1].dx = 8;
    prediction[1].dy = 4;
    prediction[1].angle_degrees = 7;
    auto full = ImageMotion::localModel(prediction, 2, 24, f);
    WindowGeometry local;
    auto original = local.consume(0, prediction, 2, true);
    const auto crop = rawToWork(180, 324, Rotation::None);
    const auto paper = rawToWork(640, 480, Rotation::None, 160, 120);
    const auto offset = cv::Matx33d(1, 0, 258, 0, 1, 70, 0, 0, 1);
    const auto reference = offset * crop.inv() * original[1].work * crop * offset.inv();
    require(full[1].index == 25 && cv::norm(paper.inv() * full[1].work * paper - reference) < 1e-7,
            "crop offset or scaling applied twice");
    // A perspective term valid on the narrow auxiliary rectangle must not
    // dictate the geometry far beyond that rectangle on the full sensor.
    prediction[1].y2 = 44;
    prediction[1].y3 = -31;
    full = ImageMotion::localModel(prediction, 2, 24, f);
    GeometryQuality gate;
    gate.fullField(true);
    require(!gate.accept(full[1].work, nullptr, f.budget) && std::abs(full[1].work(2, 0)) < 1e-10 &&
                std::abs(full[1].work(2, 1)) < 1e-10,
            "crop perspective escaped into full sensor");
    prediction[1].y2 = 360;
    prediction[1].y3 = -360;
    bool rejected = false;
    try {
        ImageMotion::localModel(prediction, 2, 24, f);
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    require(rejected, "folded network crop was silently repaired");
}

static void fullFieldLighting() {
    auto budget = std::make_shared<Budget>(Limits{});
    MemoryCanvas canvas(budget);
    const penchat_scan::DarkPaperTone tone{74, 220};
    cv::Mat image(480, 640, CV_8U, cv::Scalar(74));
    for (int x = 440; x < 640; ++x)
        image.col(x).setTo(80 - (x - 440) / 6);
    image.at<uint8_t>(200, 600) = 0;
    auto I = cv::Matx33d::eye();
    require(canvas.draw(image, I, I, true, &tone), "light correction");
    image.setTo(74);
    require(canvas.draw(image, I, I, false, &tone), "second observation");
    std::vector<uint8_t> row(640), mask(640);
    require(canvas.row(200, row.data(), mask.data(), 640) == Code::Ok, "light row");
    require(row[100] == 220 && row[600] == 0 && mask[600] && std::abs(int(row[570]) - row[639]) < 10 &&
                row[639] <= 4 * 47,
            "dark edge, capped gain or foreground ownership");
}
// A dark panel travels across an uneven lamp field. Compare the two
// sides of each seam at the same paper intensity, including the bright
// lip of the sensor. Keep single-pixel strokes at their original locations.
static void fullFieldSeams() {
    auto budget = std::make_shared<Budget>(Limits{});
    MemoryCanvas canvas(budget);
    const penchat_scan::DarkPaperTone tone{74, 220};
    const auto identity = cv::Matx33d::eye();
    constexpr int step = 64, frames = 12, width = 640 + step * (frames - 1);
    cv::Mat image(480, 640, CV_8U);
    for (int frame = 0; frame < frames; ++frame) {
        for (int y = 0; y < image.rows; ++y)
            for (int x = 0; x < image.cols; ++x) {
                int paper = 78 - std::max(0, x - 448) / 6 - std::abs(y - 224) / 15;
                if (x >= 632)
                    paper += (x - 631);
                const int world = x + frame * step;
                if (world >= 768 && world < 960)
                    paper = paper * 3 / 4;
                image.at<uint8_t>(y, x) = world % step == 32 ? 0 : paper;
            }
        auto pose = identity;
        pose(0, 2) = frame * step;
        require(canvas.draw(image, pose, identity, frame == 0, &tone), "seam draw");
    }
    require(canvas.bounds().width == width && canvas.bounds().height == 480, "missing paper edge");
    std::vector<uint8_t> row(width), mask(width);
    int worst = 0;
    for (int y : {55, 222, 410}) {
        require(canvas.row(y, row.data(), mask.data(), width) == Code::Ok, "read seam row");
        for (int x = 640; x < width; x += step) {
            require(row[x + 32] == 0 && mask[x + 32] && row[x + 31] > 65 && row[x + 33] > 65,
                    "thin stroke changed");
            if (x == 768 || x == 960) {
                require((x == 768 ? int(row[x - 1]) - row[x] : int(row[x]) - row[x - 1]) > 20,
                        "lost gray panel");
                continue;
            }
            worst = std::max(worst, std::abs(int(row[x - 1]) - row[x]));
        }
    }
    std::cout << "seam gray step=" << worst << std::endl;
    require(worst <= 14, "visible lamp seam");
    canvas.clear();
    image.setTo(74);
    require(canvas.draw(image, identity, identity, true, &tone), "fresh canvas");
    require(canvas.row(222, row.data(), mask.data(), width) == Code::Ok && row[639] == 220,
            "previous scan lighting leaked");
}
// Validate the actual 4:3 engine path, including the last eight retained
// poses. No reference transforms are fed into registration or the fake NPU.
static void fullFieldYaw(double yaw, unsigned length, const std::string &output, bool rules = false) {
    require(length >= 128 && length <= 2048 && std::isfinite(yaw), "invalid synthetic page");
    auto probe = std::make_shared<Probe>();
    Engine engine(std::make_unique<Fake>(probe));
    auto c = config(640, 480);
    c.metricPaperMotion = c.hybridMotion = c.normalizeDimPaper = c.motionAwareSelection = true;
    c.networkX = 258;
    c.networkY = 70;
    c.networkWidth = 180;
    c.networkHeight = 324;
    c.diagnosticAcceptAll = false;
    const int step = rules ? 15 : 16;
    cv::Mat page(rules ? 800 : 700, 900 + length * step, CV_8U, cv::Scalar(207));
    if (rules) {
        // Run out of corners between columns, while the sensor still sees
        // moving rules. A wrong velocity along the rules splits the next word.
        for (int x = 0; x < page.cols; x += 650)
            if (x < 1950 || x >= 3250)
                for (int y = 110; y < 800; y += 145)
                    cv::putText(page, std::to_string(x / 22 + y) + " Assembly", {x + 2, y}, 0, 2.6,
                                cv::Scalar(34), 6);
        cv::putText(page, "HLL", {2480, 388}, 0, 3, cv::Scalar(34), 8);
        for (int x : {2030, 2200, 2750, 2840, 3030, 3120})
            cv::line(page, {x, 0}, {x, 800}, cv::Scalar(31), 5);
    } else {
        for (int x = 0; x < page.cols; x += 220) {
            for (int y = 160; y < 595; y += 86)
                cv::putText(page, std::to_string(x / 22 + y) + " Abc", {x + 2, y}, 0, 1.28,
                            cv::Scalar(34), 3);
            cv::line(page, {x, 348}, {x + 220, 348}, cv::Scalar(31), 4);
        }
    }
    std::vector<cv::Point2d> centres;
    std::vector<uint64_t> sequence;
    auto scan = engine.beginScan(c, {[&](const Event &event) {
                                     if (event.kind != Event::Kind::Submitted)
                                         return;
                                     auto p =
                                         cv::Matx33d(event.rawToCanvas.data()) * cv::Vec3d(320, 240, 1);
                                     centres.emplace_back(p[0] / p[2], p[1] / p[2]);
                                     sequence.push_back(event.sequence);
                                 }});
    require(scan.code == Code::Ok, "yaw start");
    for (unsigned i = 0; i < length; ++i) {
        cv::Mat input;
        auto transform = cv::getRotationMatrix2D({320, 240}, yaw, 1.);
        transform.at<double>(0, 2) += (rules ? 0 : 100) + i * step;
        transform.at<double>(1, 2) += rules ? 160 : 100;
        cv::warpAffine(page, input, transform, {640, 480}, cv::INTER_LINEAR | cv::WARP_INVERSE_MAP);
        if (rules)
            for (int y = 0; y < 480; ++y)
                for (int x = 0; x < 640; ++x) {
                    auto &v = input.at<uint8_t>(y, x);
                    v = x < 30 ? 20
                               : std::max(0, int(v * (.43 - .000002 * (x - 354) * (x - 354) -
                                                      .000001 * (y - 240) * (y - 240))));
                }
        require(engine.pushFrame(scan.scan, input.data, 640, 480, input.step, i, 8333 * i).accepted,
                "yaw submit");
    }
    engine.endScan(scan.scan);
    auto result = engine.wait(scan.scan);
    const auto d = result->counts();
    double worst = 0, drift = 0;
    for (unsigned i = 1; i < centres.size(); ++i) {
        auto dx = double(sequence[i] - sequence[i - 1]) * step;
        worst = std::max(worst, std::abs(cv::norm(centres[i] - centres[i - 1]) - dx));
        drift = std::max(drift, std::abs(centres[i].y - centres[0].y));
    }
    std::cout << "yaw=" << yaw << " length=" << length << " selected=" << d.selected
              << " committed=" << d.committed << " image=" << d.imageWindows
              << " assisted=" << d.assistedWindows << " worst=" << worst << " drift=" << drift
              << " reason=" << result->reason() << std::endl;
    require(result->status() == Status::Complete && d.selected == d.committed &&
                d.committed == centres.size() && d.imageWindows > 1 && !probe->calls &&
                sequence.front() == 0 && sequence.back() == length - 1,
            "yaw coverage");
    if (!output.empty()) {
        const auto bounds = result->bounds();
        std::ofstream file(output + ".pgm", std::ios::binary);
        file << "P5\n" << bounds.width << " " << bounds.height << "\n255\n";
        std::vector<uint8_t> row(bounds.width), mask(bounds.width);
        for (int y = 0; y < bounds.height; ++y) {
            require(result->readRow(y, row.data(), mask.data(), row.size()) == Code::Ok,
                    "full-field read");
            file.write(reinterpret_cast<const char *>(row.data()), row.size());
        }
        require(bool(file), "write full-field result");
        std::ofstream trace(output + ".txt");
        for (size_t i = 0; i < centres.size(); ++i)
            trace << sequence[i] << " " << centres[i].x << " " << centres[i].y << "\n";
    }
    if (rules) {
        for (unsigned i = 1; i < centres.size(); ++i)
            require(std::abs(centres[i].y - centres[i - 1].y) < 3, "vertical jump across rules");
        require(worst < 2 && drift < 24, "rule tracking drift");
    } else
        require(worst < 2 && drift < step * length * .002, "yaw geometry");
    engine.releaseResult(scan.scan);
    result.reset();
    engine.shutdown();
}
static void fullFieldSwitch(int blank = 40) {
    auto probe = std::make_shared<Probe>();
    Engine engine(std::make_unique<Fake>(probe));
    auto c = config(640, 480);
    c.metricPaperMotion = c.hybridMotion = true;
    c.networkX = 258;
    c.networkY = 70;
    c.networkWidth = 180;
    c.networkHeight = 324;
    cv::Mat paper(480, 1500, CV_8U, cv::Scalar(202));
    for (int y = 53; y < 460; y += 92)
        for (int x = 20; x < 1400; x += 180)
            cv::putText(paper, std::to_string(x + y) + " line", {x, y}, 0, 1.15, cv::Scalar(18), 3);
    auto scan = engine.beginScan(c);
    require(scan.code == Code::Ok, "full switch start");
    for (int i = 0; i < 80; ++i) {
        // A blank frame entirely inside a later frozen overlap must not
        // charge that later window for another inference.
        cv::Mat input = paper(cv::Rect((i * 9) / 2, 0, 640, 480)).clone();
        if (i == blank)
            input.setTo(202);
        require(engine.pushFrame(scan.scan, input.data, 640, 480, input.step, i, 8333 * i).accepted,
                "switch input");
    }
    engine.endScan(scan.scan);
    auto r = engine.wait(scan.scan);
    const auto d = r->counts();
    std::cout << "switch image=" << d.imageWindows << " model=" << d.assistedWindows
              << " committed=" << d.committed << " width=" << r->bounds().width
              << " reason=" << r->reason() << std::endl;
    require(d.missingLinks && d.firstMissingSequence == unsigned(blank) &&
                d.lastMissingSequence == unsigned(blank + 1),
            "missing link diagnostic");
    require(d.imageWindows == 2 && d.assistedWindows == 1 && probe->calls == 1 && d.committed == 80 &&
                r->status() == Status::Complete && std::abs(r->bounds().width - 995) <= 8,
            "auxiliary/full-field handoff");
    engine.releaseResult(scan.scan);
    r.reset();
    engine.shutdown();
}
static void stationaryCover() {
    // The left and right bezels contain strong vertical edges. Only the
    // central printed sheet moves. A stationary majority must not hide it.
    cv::Mat image(60, 80, CV_8U);
    for (int y = 0; y < 60; ++y)
        for (int x = 0; x < 80; ++x)
            image.at<uint8_t>(y, x) = x < 20 || x >= 60 ? (x % 20 < 9 ? 20 : 225) : 160;
    cv::Mat next = image.clone();
    for (int y : {4, 24, 44}) {
        cv::putText(image, "H", {36, y + 11}, 0, .44, cv::Scalar(40), 1);
        cv::putText(next, "H", {30, y + 11}, 0, .44, cv::Scalar(40), 1);
    }
    cv::Point shift;
    require(paperShift(next, image, shift) && shift == cv::Point(6, 0),
            "stationary cover suppressed paper motion");
}

// Fast, oblique travel across rules and back onto ink. Measure the same
// world points on both sides of each seam, not just the overall canvas.
static void fastPerspective(bool fastStart = false, int gap = 0) {
    auto probe = std::make_shared<Probe>();
    Engine engine(std::make_unique<Fake>(probe));
    auto c = config(640, 480);
    c.metricPaperMotion = c.hybridMotion = c.motionAwareSelection = c.normalizeDimPaper = true;
    c.networkX = 258;
    c.networkY = 70;
    c.networkWidth = 180;
    c.networkHeight = 324;
    c.diagnosticAcceptAll = false;
    cv::Mat page(800, 5700, CV_8U, cv::Scalar(207));
    for (int y = 80; y < 800; y += 125)
        for (int x = 0; x < 5600; x += 630)
            if (x != 2520)
                cv::putText(page, std::to_string(x + y) + " Assembly", {x + 8, y}, 0, 2.2,
                            cv::Scalar(34), 5);
    cv::putText(page, "HLL", {2600, 390}, 0, 2.9, cv::Scalar(22), 7);
    for (int x : {2840, 2920, 3070})
        cv::line(page, {x, 0}, {x, 799}, cv::Scalar(23), 6);
    if (gap) {
        page(cv::Rect(2240, 0, 2060, page.rows)).setTo(200);
        cv::putText(page, "HLL", {2420, 400}, 0, 3.1, cv::Scalar(25), 7);
        for (int x : {2670, 2760, 2890})
            cv::line(page, {x, 0}, {x, 799}, cv::Scalar(58), 7);
        int y = 280;
        for (const char *line : {"Assembly language instructions", "code with simple sequences",
                                 "known as mnemonics and labels"}) {
            cv::putText(page, line, {2890 + gap, y}, 0, 2.5, cv::Scalar(34), 7);
            y += 122;
        }
    }
    using H = cv::Matx33d;
    const H centre(1, 0, 320, 0, 1, 240, 0, 0, 1);
    const H lens = centre * H(1, -.085, 0, .085, 1, 0, .00038, .00004, 1) * centre.inv();
    std::vector<std::pair<uint64_t, H>> poses;
    auto scan = engine.beginScan(c, {[&](const Event &e) {
                                     if (e.kind == Event::Kind::Submitted)
                                         poses.emplace_back(e.sequence, H(e.rawToCanvas.data()));
                                 }});
    require(scan.code == Code::Ok, "fast begin");
    auto capture = [&](unsigned i) {
        double t = i / 141.;
        double lead = fastStart ? 135. : 0.;
        double x =
            160 + (i ? lead : 0.) + (4650 - lead) * (t - .54 * std::sin(6.2831853 * t) / 6.2831853);
        return H(1, 0, x, 0, 1, 160, 0, 0, 1) * lens;
    };
    for (unsigned i = 0; i < 142; ++i) {
        cv::Mat pixel;
        cv::warpPerspective(page, pixel, capture(i), {640, 480},
                            cv::INTER_LINEAR | cv::WARP_INVERSE_MAP, cv::BORDER_REPLICATE);
        if (i >= 65 && i < 90)
            cv::blur(pixel, pixel, {11, 3});
        for (int y = 0; y < 480; y++)
            for (int x = 0; x < 640; x++) {
                auto &v = pixel.at<uint8_t>(y, x);
                v = x < 32 ? 22
                           : int(v * (.44 - .000002 * (x - 354) * (x - 354) -
                                      .000001 * (y - 240) * (y - 240)));
            }
        require(engine.pushFrame(scan.scan, pixel.data, 640, 480, pixel.step, i, 8333 * i).accepted,
                "fast input");
    }
    engine.endScan(scan.scan);
    auto r = engine.wait(scan.scan);
    auto d = r->counts();
    auto project = [](const H &h, cv::Point2d p) {
        auto q = h * cv::Vec3d(p.x, p.y, 1);
        return cv::Point2d(q[0] / q[2], q[1] / q[2]);
    };
    double seam = 0, drift = 0;
    for (unsigned i = 1; i < poses.size(); ++i) {
        const auto &a = poses[i - 1], &b = poses[i];
        const H relative = capture(b.first).inv() * capture(a.first);
        for (double y : {150., 240., 330.}) {
            cv::Point2d p(620, y);
            seam = std::max(seam,
                            cv::norm(project(a.second, p) - project(b.second, project(relative, p))));
        }
        drift = std::max(
            drift, std::abs(project(b.second, {320, 240}).y - project(poses[0].second, {320, 240}).y));
    }
    std::cout << "fast committed=" << d.committed << " model=" << d.assistedWindows
              << " wide=" << d.wideRecovered << " seam=" << seam << " drift=" << drift
              << " reason=" << r->reason() << std::endl;
    require(r->status() == Status::Complete && poses.size() == d.selected &&
                d.committed == d.selected && poses.size() > 32 && poses.front().first == 0 &&
                poses.back().first == 141,
            "fast coverage");
    if (gap)
        require(d.ruleSteps && !d.missingLinks, "rules did not bridge the text gap");
    require(!probe->calls && (!fastStart || d.wideRecovered > 0) && seam < 3 && drift < 24,
            "fast seam stability");
    engine.releaseResult(scan.scan);
    r.reset();
    engine.shutdown();
}

static void ruleAdvanceGuard() {
    GeometryQuality gate;
    gate.fullField(true);
    gate.verifyTranslation(true);
    auto budget = std::make_shared<Budget>(Limits{});
    std::array<uint8_t, 80 * 60> blank{};
    const auto id = cv::Matx33d::eye();
    require(!gate.accept(id, blank.data(), budget), "rule initial");
    require(gate.accept(id, blank.data(), budget, 9) != nullptr, "collapsed rule advance accepted");
    auto step = id;
    step(0, 2) = 18;
    require(!gate.accept(step, blank.data(), budget, 9), "consistent rule advance rejected");

    // A trailing table column: the fit compressed a 14-column step
    // into 11. Require direct evidence before displacing the suffix.
    gate.clear();
    gate.fullField(false);
    cv::Mat page(144, 94, CV_8U, cv::Scalar(205));
    cv::line(page, {48,0}, {48,143}, cv::Scalar(75), 2);
    cv::putText(page, "01", {17, 84}, 0, .7, cv::Scalar(40), 2);
    auto left = page.colRange(0,80).clone(), right = page.colRange(14,94).clone();
    require(!gate.accept(id, left.data, budget), "border origin");
    step(0,2) = 22;
    require(gate.accept(step, right.data, budget, 14) != nullptr, "collapsed border");
    require(gate.alignRule(step, left.data, 14)(0,2) == 22, "false correction");
    const auto fixed = gate.alignRule(step, right.data, 14);
    require(std::abs(fixed(0,2) - 28.) < .01 &&
            !gate.accept(fixed, right.data, budget, 14), "border not recovered");
    require(gate.alignRule(step, right.data, 0)(0,2) == 28, "suffix reset");
    gate.clear();
    require(gate.alignRule(step, right.data, 0)(0,2) == 22, "offset leaked");
}
// An occluded corner has no observation. A later view may fill it, but
// must never replace a dark stroke that was already visible.
static void paperAperture() {
    MemoryCanvas canvas(std::make_shared<Budget>(Limits{}));
    const penchat_scan::DarkPaperTone tone{74, 220};
    auto id = cv::Matx33d::eye();
    cv::Mat image(480, 640, CV_8U, cv::Scalar(74));
    image.colRange(0, 20).setTo(91);
    image.colRange(20, 40).setTo(26);
    for (int x = 480; x < 640; ++x)
        for (int y = 0; y < (x - 480) * .65; y++)
            image.at<uint8_t>(y, x) = 21;
    // Highlight across the otherwise continuous edge of the housing.
    image(cv::Rect(599, 20, 41, 14)).setTo(34);
    image.at<uint8_t>(180, 623) = 0;
    require(canvas.draw(image, id, id, true, &tone), "aperture draw");
    auto pixel = [&](int x, int y) {
        auto b = canvas.bounds();
        std::vector<uint8_t> g(b.width), m(b.width);
        require(x >= b.x && x < b.x + b.width &&
                    canvas.row(y - b.y, g.data(), m.data(), g.size()) == Code::Ok,
                "aperture row");
        return m[x - b.x] ? int(g[x - b.x]) : -1;
    };
    require(pixel(620, 55) == -1 && pixel(620, 116) > 150 && pixel(623, 180) == 0,
            "corner shadow or ink");
    require(pixel(78, 26) == -1 && pixel(78, 434) == -1 && pixel(78, 196) > 150, "fixed housing");
    auto moved = id;
    moved(0, 2) = 144;
    require(canvas.draw(image, moved, id, false, &tone), "following paper");
    require(pixel(620, 55) > 150 && pixel(623, 180) == 0, "lost overlap ownership");
    require(pixel(764, 55) == -1, "last shadow committed");
    auto b = canvas.bounds();
    std::vector<uint8_t> g(b.width * b.height), m(g.size());
    canvas.compact();
    require(canvas.preview(b.width / 2, b.height / 2, g.data(), m.data(), g.size()) == Code::Ok,
            "aperture preview");
    for (int y = 0; y < b.height / 2; y++)
        for (int x = 0; x < b.width / 2; x += 33) {
            int wx = int((x + .5) * b.width / (b.width / 2)) + b.x;
            int wy = int((y + .5) * b.height / (b.height / 2)) + b.y;
            int k = y * (b.width / 2) + x;
            require(pixel(wx, wy) == (m[k] ? int(g[k]) : -1), "preview/original support differs");
        }
    canvas.clear();
    image.setTo(74);
    image.colRange(0, 20).setTo(91);
    image.colRange(20, 40).setTo(26);
    image(cv::Rect(490, 0, 150, 90)).setTo(21);
    require(canvas.draw(image, id, id, true, &tone) && pixel(623, 58) >= 0, "printed box masked");
    canvas.clear();
    constexpr int count = 12, step = 63;
    for (int i = 0; i < count; i++) {
        auto h = id;
        h(0, 2) = i * step;
        h(1, 0) = .12;
        require(canvas.draw(image, h, id, !i, &tone), "tilted aperture");
    }
    b = canvas.bounds();
    std::vector<int> top(b.width, b.height), bottom(b.width, -1);
    for (int y = 0; y < b.height; y++) {
        require(canvas.row(y, g.data(), m.data(), g.size()) == Code::Ok, "tilted row");
        for (int x = 0; x < b.width; x++)
            if (m[x]) {
                top[x] = std::min(top[x], y);
                bottom[x] = y;
            }
    }
    for (int x = 400; x < b.width - 400; ++x)
        require(bottom[x] - top[x] > 430 && std::abs(top[x] - top[x - 1]) <= 2 &&
                    std::abs(bottom[x] - bottom[x - 1]) <= 2,
                "stepped outline");
}

// The pen runs diagonally across unruled print. Check a fixed page line,
// not the moving centre of the sensor, across several window handoffs.
static void printedBaseline() {
    auto probe = std::make_shared<Probe>();
    Engine engine(std::make_unique<Fake>(probe));
    auto c = config(640, 480);
    c.metricPaperMotion = c.hybridMotion = c.motionAwareSelection = c.normalizeDimPaper = true;
    c.networkX = 258;
    c.networkY = 70;
    c.networkWidth = 180;
    c.networkHeight = 324;
    c.diagnosticAcceptAll = false;
    constexpr int length = 384;
    cv::Mat page(1000, 9100, CV_8U, cv::Scalar(200));
    for (int i = 0; i < 10; i++) {
        int x = 8 + i * 910;
        cv::putText(page, "ABC " + std::to_string(i) + " right edge ", {x, 428}, 0, 3., cv::Scalar(22),
                    6);
        cv::putText(page, "Scan " + std::to_string(i) + " text lines", {x, 548}, 0, 2.8, cv::Scalar(33),
                    6);
        cv::putText(page, "Letters 97531 " + std::to_string(i), {x, 668}, 0, 2.5, cv::Scalar(38), 5);
    }
    using H = cv::Matx33d;
    auto capture = [](int i) {
        double a = .1 + .04 * std::sin(i * .025);
        return H(1, 0, 470 + 20 * i, 0, 1, 475 + .32 * i, 0, 0, 1) *
               H(cos(a), sin(a), 0, -sin(a), cos(a), 0, .00008, .00002, 1) *
               H(1, 0, -320, 0, 1, -240, 0, 0, 1);
    };
    std::vector<double> line;
    auto scan = engine.beginScan(c, {[&](const Event &e) {
                                     if (e.kind != Event::Kind::Submitted)
                                         return;
                                     auto q = H(e.rawToCanvas.data()) * capture(e.sequence).inv() *
                                              cv::Vec3d(470 + 20 * e.sequence, 548, 1);
                                     line.push_back(q[1] / q[2]);
                                 }});
    require(scan.code == Code::Ok, "baseline start");
    for (int i = 0; i < length; i++) {
        cv::Mat frame;
        cv::warpPerspective(page, frame, capture(i), {640, 480},
                            cv::INTER_LINEAR | cv::WARP_INVERSE_MAP, cv::BORDER_REPLICATE);
        require(engine.pushFrame(scan.scan, frame.data, 640, 480, frame.step, i, i * 8333).accepted,
                "baseline submit");
    }
    engine.endScan(scan.scan);
    auto result = engine.wait(scan.scan);
    auto counts = result->counts();
    require(result->status() == Status::Complete && counts.selected == line.size() &&
                line.size() > 96 && !probe->calls,
            "baseline coverage");
    auto range = std::minmax_element(line.begin(), line.end());
    std::cout << "printed baseline spread=" << *range.second - *range.first << std::endl;
    require(*range.second - *range.first < 12, "printed baseline drifts along pen path");
    engine.releaseResult(scan.scan);
    result.reset();
    engine.shutdown();
}

// Weak paper texture across a gap followed by deceleration and a small
// release wobble. A static corner of the pen must not own the sheet.
static void sparsePaperMotion() {
    auto budget = std::make_shared<Budget>(Limits{});
    ImageMotion motion;
    cv::Mat paper(60, 180, CV_8U);
    cv::RNG rng(6741);
    rng.fill(paper, cv::RNG::UNIFORM, 138, 156);
    std::vector<FramePtr> frames;
    int x = 0;
    for (int delta : {0, 12, 11, 10, 7, 2, 1, -2, 0}) {
        auto f = std::make_shared<Frame>();
        f->width = 640;
        f->height = 480;
        f->modelField = {258, 70, 180, 324};
        f->index = frames.size();
        f->timestamp = 25000 * f->index;
        f->budget = budget;
        ++budget->frameCount;
        f->storage.allocate(640 * 480, budget, budget->frames);
        f->model.allocate(80 * 60, budget, budget->frames);
        x += delta;
        auto a = f->thumbnail();
        if (frames.size() == 8)
            a.setTo(160);
        else {
            paper(cv::Rect(x, 0, 80, 60)).copyTo(a);
            for (int i = 0; i < a.cols; i++)
                a.col(i) += 30 - std::abs(i - 40) / 2;
            a.colRange(0, 4).setTo(5);
            // Strong edge glare keeps the corner detector from seeing
            // the weak two-dimensional paper texture.
            a(cv::Rect(0, 0, 5, 6)).setTo(243);
            a(cv::Rect(0, 51, 5, 6)).setTo(243);
        }
        auto raw = f->raw();
        cv::resize(a, raw, raw.size(), 0, 0, cv::INTER_LINEAR);
        motion.observe(*f);
        if (f->index > 0 && f->index < 8) {
            const auto &link = *f->links;
            require(!link.ambiguous, "sparse motion missing");
            auto p = link.adjacent.local * cv::Vec3d(40, 30, 1);
            require(std::abs(p[0] / p[2] - 40 - delta) < .6 && std::abs(p[1] / p[2] - 30) < .6,
                    "sparse shift wrong");
        }
        frames.push_back(f);
    }
    std::vector<Pose> poses;
    require(frames.back()->links->ambiguous && !ImageMotion::propose(frames, poses),
            "blank motion invented");
    frames.pop_back();
    require(std::any_of(frames.begin() + 1, frames.end(),
                        [](const FramePtr &f) { return f->links->texture; }),
            "texture fallback not exercised");
}

static void hybridPipeline() {
    sparsePaperMotion();
    paperAperture();
    printedBaseline();
    ruleAdvanceGuard();
    for (int gap : {120, 160, 240, 320})
        fastPerspective(false, gap);
    fastPerspective();
    fastPerspective(true);
    stationaryCover();
    fullFieldSwitch();
    fullFieldSwitch(51);
    edgeMotion();
    auxiliaryField();
    fullFieldLighting();
    fullFieldSeams();
    for (double yaw : {-7., 0., 7.})
        fullFieldYaw(yaw, 330, "", true);
    fullPaper();
    for (int n : {2, 8, 31, 32, 33, 56, 57, 80, 81, 120}) {
        auto probe = std::make_shared<Probe>();
        Engine engine(std::make_unique<Fake>(probe));
        auto c = config(180,324);
        c.metricPaperMotion = c.hybridMotion = true;
        c.motionAwareSelection = c.normalizeDimPaper = true;
        c.diagnosticAcceptAll = n != 120;
        cv::Mat page(324, 2000, CV_8U, cv::Scalar(190));
        for (int x=0; x<1820; x+=180)
            for (int y=34; y<324; y+=49)
                cv::putText(page, std::to_string(x+y)+" text", {x,y}, 0, .73, cv::Scalar(20), 2);
        auto scan = engine.beginScan(c);
        require(scan.code == Code::Ok, "hybrid begin");
        for (int i=0; i<n; ++i) {
            const auto pixels = page(cv::Rect(i*(n==120 ? 2 : 9),0,180,324));
            require(engine.pushFrame(scan.scan,pixels.data,180,324,pixels.step,i,8333*i).accepted,
                    "hybrid admission");
        }
        engine.endScan(scan.scan);
        auto result = engine.wait(scan.scan);
        const auto counts = result->counts();
        std::cout<<"n="<<n<<" selected="<<counts.selected<<" image="<<counts.imageWindows
                 <<" model="<<counts.assistedWindows<<" committed="<<counts.committed
                 <<" reason="<<result->reason()<<std::endl;
        require(result->status()==Status::Complete && counts.selected==counts.committed &&
                counts.selected+counts.filtered==unsigned(n) && !counts.unlocated, "hybrid coverage");
        require(counts.imageWindows>0 && counts.assistedWindows==0 && !probe->calls,
                "reliable paper unexpectedly requested NPU");
        require(counts.imageWindows==std::max<std::uint64_t>(1,(counts.selected+15)/24), "unexpected hybrid window count");
        require(n==120 ? counts.selected<60 : counts.selected==unsigned(n), "hybrid selection");
        engine.releaseResult(scan.scan);result.reset();engine.shutdown();
        require(!engine.metrics().frames && !engine.metrics().sessions,"hybrid resources");
    }
}
static void cpuScan(int width, int height, bool full, int count, int blank = -1, int resume = -1, int again = -1) {
    std::atomic<bool> stop{false}, preview{false};
    std::vector<uint64_t> submitted;
    Engine engine(Engine::ImageOnly{});
    auto c = config(width, height);
    require(engine.beginScan(c).code == Code::InvalidArgument, "CPU requires image motion");
    c.motionAwareSelection = c.metricPaperMotion = c.hybridMotion = true;
    c.diagnosticAcceptAll = blank >= 0;
    if (full) {
        c.wholePaper = true;
        c.normalizeDimPaper = true;
    } else {
        c.rotation = Rotation::CounterClockwise90;
        auto calibration = std::make_shared<Calibration>(*c.calibration);
        calibration->rotation = c.rotation;
        c.calibration = calibration;
    }
    require(engine.prepareModel() == Code::Ok, "CPU preparation");
    for (int i = 0; i < 2000 && engine.modelPreparation().state == ModelState::Preparing; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    require(engine.modelPreparation().state == ModelState::Ready && !engine.metrics().modelLoaded,
            "CPU backend loaded a model");
    auto scan = engine.beginScan(c, {[&](const Event &e) {
        if (e.kind == Event::Kind::StopRequested)
            stop = true;
        if (e.kind == Event::Kind::Preview)
            preview = true;
        if (e.kind == Event::Kind::Submitted)
            submitted.push_back(e.sequence);
    }});
    require(scan.code == Code::Ok, "CPU begin");
    int w = full ? width : height, h = full ? height : width, step = w / 10;
    cv::Mat page(h, w + step * count, CV_8U, cv::Scalar(197));
    cv::RNG rng(791);
    for (int y = 48; y < h - 25; y += 65)
        for (int x = 14; x + 120 < page.cols; x += 120)
            cv::putText(page, std::to_string(rng.uniform(100, 999)), {x, y}, 0, 1.42, cv::Scalar(31),
                        4);
    for (int i = 0; i < count; i++) {
        cv::Mat view = page(cv::Rect(i * step, 0, w, h)), raw;
        if (full)
            raw = view;
        else
            cv::rotate(view, raw, cv::ROTATE_90_CLOCKWISE);
        if (resume > 0 && i == 40) {
            // Let the renderer process the first break with the tip still
            // down. Enqueuing the entire stroke before processing hid this bug.
            for (int j = 0; j < 5000 && !preview && !stop; ++j)
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            require(preview && !stop, "local mismatch stopped capture before release");
        }
        if ((blank >= 0 && i >= blank && (resume < 0 || i < resume)) || i == again)
            raw = cv::Mat(height, width, CV_8U, cv::Scalar(199));
        require(
            engine.pushFrame(scan.scan, raw.data, width, height, raw.step, i, 8333 * (i + 1)).accepted,
            "CPU push");
    }
    engine.endScan(scan.scan);
    auto r = engine.wait(scan.scan);
    auto d = r->counts();
    auto b = r->bounds();
    std::cout << "CPU " << width << "x" << height << " n=" << count << " blank=" << blank
              << " committed=" << d.committed << " selected=" << d.selected << " pending=" << d.pending
              << " unlocated=" << d.unlocated << " image=" << d.imageWindows << " width=" << b.width
              << " expected=" << w + (count - 1) * step << " reason=" << r->reason() << std::endl;
    require(!d.inferenceBatches && !d.assistedWindows && !engine.metrics().modelLoaded && !d.pending,
            "NPU path");
    if (resume > 0) {
        require(!stop && r->status() == Status::Segmented && !d.estimatedGaps,
                "uncertain interval must be reported, not guessed");
        const unsigned breaks = (blank > 0) + (again >= 0);
        require(d.segmentBreaks == breaks && d.selected == unsigned(count) &&
                    d.committed + d.unlocated == d.selected && submitted.size() == d.committed &&
                    d.unlocated == unsigned(resume - blank + (again >= 0)) &&
                    d.unlocatedStart == (blank ? 0u : unsigned(resume)) && !d.unlocatedEnd,
                "incorrect coverage after break");
        unsigned held = 0, painted = 0;
        for (int i = 0; i < count; ++i) {
            if ((i >= blank && i < resume) || i == again)
                require(r->unlocatedFrame(held++).sequence == unsigned(i), "lost unresolved frame");
            else
                require(submitted.at(painted++) == unsigned(i), "duplicate or missing submitted frame");
        }
        std::vector<uint8_t> gray(b.width), mask(b.width), occupied(b.width);
        for (int row = 0; row < b.height; ++row) {
            require(r->readRow(row, gray.data(), mask.data(), b.width) == Code::Ok, "piece row");
            for (int x = 0; x < b.width; ++x)
                occupied[x] |= mask[x];
        }
        unsigned gaps = 0;
        int space = 0;
        for (auto pixel : occupied) {
            if (pixel) {
                if (space >= 8) ++gaps;
                space = 0;
            } else ++space;
        }
        require(gaps == breaks, "expected truly uncovered separators");
    } else if (blank < 0) {
        require(r->status() == Status::Complete && d.committed == d.selected && d.committed > 1,
                "incomplete CPU scan");
        require(std::abs(b.width - (w + (count - 1) * step)) < w * .1, "CPU width");
    } else {
        require(d.unlocated == unsigned(count - blank) && !d.unlocatedStart &&
                d.unlocatedEnd == (blank ? d.unlocated : 0) && d.committed == unsigned(blank),
                "lost failed tail");
        require(r->status() == (blank ? Status::Segmented : Status::LocalizationFailed),
                "wrong partial state");
        require(r->reason().find("paper_motion_") == 0, "missing failure reason");
    }
    engine.releaseResult(scan.scan);
    r.reset();
    engine.shutdown();
    require(!engine.metrics().frames, "leaked CPU frames");
}
// Exercise sparse text and the transition through ruled columns, not just
// dense stationary patterns. Measure the projected centre on the page.
static void uprightColumns(cv::Size sensor, int step, double yaw, int gapMode = -1,
                           bool grain = false) {
    Engine engine(Engine::ImageOnly{});
    auto c = config(sensor.width, sensor.height);
    c.diagnosticAcceptAll = false;
    c.rotation = Rotation::CounterClockwise90;
    auto calibration = std::make_shared<Calibration>(*c.calibration);
    calibration->rotation = c.rotation;
    c.calibration = calibration;
    c.motionAwareSelection = c.metricPaperMotion = c.hybridMotion = true;
    const int w = sensor.height, h = sensor.width;
    cv::Mat paper(h + 200, 6600, CV_8U, cv::Scalar(195));
    c.uprightPaper = sensor == cv::Size(640, 480) || sensor == cv::Size(752, 440);
    const bool wide = gapMode >= 0;
    // Grain moves with the sheet; independent sensor noise is added after the warp.
    if (grain) {
        cv::Mat texture(paper.size(), CV_8S);
        cv::RNG seed(523 + gapMode);
        seed.fill(texture, cv::RNG::NORMAL, 0, 12);
        cv::add(paper, texture, paper, cv::noArray(), CV_8U);
    }
    for (int row = -1; row <= 1; ++row)
        for (int i = 0; i < (wide ? 8 : 11); ++i) {
            if (grain ? (i == 3 || i == 4) : (i == 3 && (!wide || gapMode >= 2)))
                continue;
            cv::putText(paper, std::string(i % 2 ? "Text " : "Scan ") + std::to_string(i) + " xy",
                        {i * (wide ? 790 : 580) + 50, paper.rows / 2 + row * 136}, 0, 3.,
                        cv::Scalar(20), 7);
        }
    auto rule = [&](int x, int color, int width, int margin) {
        cv::line(paper, {x, margin}, {x, paper.rows - margin - 1}, cv::Scalar(color), width);
    };
    if (!wide) {
        for (int x : {1810, 1930, 2070, 2180, 2240})
            rule(x, 25, 7, 70);
    } else if (!grain && gapMode >= 2) {
        for (int x : {2450, 2650, 2920, 3010})
            rule(x, 25, 7, 70);
        if (gapMode == 4)
            for (int x = 2200; x < 3300; x += 77)
                cv::line(paper, {x, 5}, {x, paper.rows - 3}, cv::Scalar(55), 3);
    }
    double last = 0, worst = 0;
    const int count = 5200 / step;
    auto scan = engine.beginScan(c, {[&](const Event &e) {
                                     if (e.kind != Event::Kind::Submitted)
                                         return;
                                     auto point =
                                         cv::Matx33d(e.rawToCanvas.data()) * cv::Vec3d(h / 2, w / 2, 1);
                                     last = point[0] / point[2] - w / 2;
                                     worst =
                                         std::max(worst, std::abs(last - double(e.sequence) * step));
                                 }});
    require(scan.code == Code::Ok, "upright scan start");
    const double co = std::cos(yaw), si = std::sin(yaw);
    cv::RNG rng(wide ? 307 + gapMode : 310);
    for (int i = 0; i < count; i++) {
        cv::Mat frame, raw;
        cv::Matx23d view(co, si, 200 + i * step - si * h * .5, -si, co, 110 + si * w * .5);
        cv::warpAffine(paper, frame, view, {w, h}, cv::INTER_LINEAR | cv::WARP_INVERSE_MAP,
                       cv::BORDER_REPLICATE);
        if (gapMode == 5)
            cv::blur(frame, frame, {13, 3});
        cv::Mat noise(frame.size(), CV_8S);
        rng.fill(noise, cv::RNG::UNIFORM, -4, 5);
        cv::add(frame, noise, frame, cv::noArray(), CV_8U);
        cv::rotate(frame, raw, cv::ROTATE_90_CLOCKWISE);
        require(engine.pushFrame(scan.scan, raw.data, h, w, raw.step, i, 8333 * i).accepted,
                "upright push");
    }
    engine.endScan(scan.scan);
    auto result = engine.wait(scan.scan);
    auto counts = result->counts();
    std::cout << "upright columns " << sensor << " step=" << step << " projected=" << last
              << " estimated=" << counts.estimatedGaps << " texture=" << counts.textureSteps
              << " worst=" << worst << " reason=" << result->reason() << std::endl;
    require(result->status() == Status::Complete && !counts.inferenceBatches && !counts.unlocated &&
                counts.committed == counts.selected && counts.selected > 32,
            "upright columns broken");
    if (!wide)
        require(std::abs(last - (count - 1) * step) < 50 && worst < 60, "upright scale drift");
    else
        require(worst < .02 * (count - 1) * step, "gap scale drift");
    if (grain)
        require(!counts.estimatedGaps && counts.textureSteps > 0, "grain was not measured");
    if (wide && !grain && w == 360 && gapMode == 1)
        require(counts.estimatedGaps > 0, "unreported gap");
    engine.releaseResult(scan.scan);
    result.reset();
    engine.shutdown();
}

static void paperExposureOverlap() {
    MemoryCanvas canvas(std::make_shared<Budget>(Limits{}));
    auto identity = cv::Matx33d::eye();
    const penchat_scan::DarkPaperTone tone{75, 220};
    cv::Mat paper(480, 640, CV_8U);
    for (int i = 0; i < 10; ++i) {
        for (int y = 0; y < 480; ++y)
            for (int x = 0; x < 640; ++x) {
                int level = 84 - std::max(0, x - 430) / 6;
                if (x < 20)
                    level = 91;
                else if (x < 40)
                    level = 26;
                else if (i % 2)
                    level = level * 91 / 100;
                paper.at<uint8_t>(y, x) = level;
            }
        paper.col(600).setTo(0);
        auto h = identity;
        h(0, 2) = i * 72;
        require(canvas.draw(paper, h, identity, !i, &tone), "exposure draw");
    }
    auto b = canvas.bounds();
    std::vector<uint8_t> g(b.width), m(b.width);
    require(canvas.row(200 - b.y, g.data(), m.data(), g.size()) == Code::Ok, "exposure row");
    int worst = 0;
    for (int k = 0; k < 9; k++) {
        int x = 640 + k * 72 - b.x;
        require(m[x - 40] && g[x - 40] == 0, "overlap erased ink");
        worst = std::max(worst, std::abs(g[x - 4] - g[x + 4]));
    }
    std::cout << "overlap step=" << worst << std::endl;
    require(worst <= 14, "exposure discontinuity");
}

// Deliberate yaw and diagonal hand travel across 10,800 paper pixels.
// Measure a fixed printed baseline, not the changing height of the pen.
static void uprightLongText(cv::Size sensor, int mode) {
    using H = cv::Matx33d;
    const int w = sensor.width, h = sensor.height;
    auto c = config(w, h);
    auto k = std::make_shared<Calibration>(*c.calibration);
    k->rotation = c.rotation = Rotation::CounterClockwise90;
    c.calibration = k;
    c.diagnosticAcceptAll = false;
    c.motionAwareSelection = c.metricPaperMotion = c.hybridMotion = c.uprightPaper = true;
    Engine engine(Engine::ImageOnly{});
    cv::Mat page(1200, 12400, CV_8U, cv::Scalar(195));
    const char *words[] = {"Word ", "Line ", "Scan ", "Text ", "Flow "};
    for (int r = -2; r <= 2; ++r)
        for (int i = 0; i < 16; ++i)
            cv::putText(page, words[r + 2] + std::to_string(i) + " abcD",
                        {i * 790 + 50 + r * 71, 600 + r * 136}, 0, 2.7, cv::Scalar(20), 6);
    const auto capture = [&](int i) {
        const double yaw = .055 + .05 * std::sin(i * .043);
        const double y = 600 + (i - 180) * 30 * (mode == 3 ? -.014 : 0.);
        const double co = std::cos(yaw), si = std::sin(yaw);
        return H(1, 0, 350 + i * 30, 0, 1, y, 0, 0, 1) *
               H(co, si, 0, -si, co, 0, 0, 0, 1) * H(1, 0, -h * .5, 0, 1, -w * .5, 0, 0, 1);
    };
    double first = 0, worst = 0;
    unsigned submitted = 0;
    auto scan = engine.beginScan(c, {[&](const Event &ev) {
        if (ev.kind != Event::Kind::Submitted)
            return;
        auto map = H(ev.rawToCanvas.data()) * H(0,-1,w-1,1,0,0,0,0,1) * capture(int(ev.sequence)).inv();
        auto point = map * cv::Vec3d(350 + ev.sequence * 30, 600, 1);
        const double y = point[1] / point[2];
        if (!submitted++)
            first = y;
        worst = std::max(worst, std::abs(y - first));
    }});
    require(scan.code == Code::Ok, "long upright start");
    cv::RNG rng(302 + mode);
    for (int i = 0; i <= 360; ++i) {
        cv::Mat u, raw;
        cv::warpPerspective(page, u, capture(i), {h, w}, cv::INTER_LINEAR | cv::WARP_INVERSE_MAP,
                            cv::BORDER_REPLICATE);
        cv::Mat noise(u.size(), CV_8S);
        rng.fill(noise, cv::RNG::UNIFORM, -4, 5);
        cv::add(u, noise, u, cv::noArray(), CV_8U);
        cv::rotate(u, raw, cv::ROTATE_90_CLOCKWISE);
        require(engine.pushFrame(scan.scan, raw.data, w, h, raw.step, i, i * 8333).accepted,
                "long upright ingress");
    }
    engine.endScan(scan.scan);
    auto r = engine.wait(scan.scan);
    require(r->status() == Status::Complete && r->counts().committed == submitted &&
            submitted == r->counts().selected && submitted > 120 && !r->counts().unlocated &&
            !r->counts().estimatedGaps && worst < 6., "long upright baseline drift");
    engine.releaseResult(r);
}

static void calibratedOverlap() {
    MemoryCanvas canvas(std::make_shared<Budget>(Limits{}));
    auto h = cv::Matx33d::eye();
    cv::Mat field(480, 640, CV_8U, cv::Scalar(181));
    field.col(30).setTo(22);
    field.col(550).setTo(0);
    require(canvas.draw(field, h, h, true, nullptr, true), "calibrated first");
    canvas.compact();
    field.setTo(211);
    h(0, 2) = 90;
    require(canvas.draw(field, h, cv::Matx33d::eye(), false, nullptr, true), "calibrated second");
    std::vector<uint8_t> g(730), m(730);
    require(canvas.bounds().width == 730 && canvas.row(3, g.data(), m.data(), g.size()) == Code::Ok,
            "calibrated row");
    for (int x = 0; x < 730; ++x)
        require(m[x] && g[x] == (x == 30 ? 22 : x == 550 ? 0 : x < 640 ? 181 : 211),
                "overlap changed gain, masked edges or erased ink");

    // A falloff along the last sensor rows repeats as vertical bands
    // after rotation. Seams must not change the brightness of black ink.
    canvas.clear();
    const auto rotate = rawToWork(640, 480, Rotation::CounterClockwise90, 480, 640);
    for (int y = 0; y < field.rows; ++y) {
        const double t = std::max(0., (y / 480. - .655) / .32);
        field.row(y).setTo(std::round(150 * (1 - .16 * t * t)));
    }
    field.col(439).setTo(0);
    for (int i = 0; i < 5; ++i) {
        auto pose = rotate;
        pose(0, 2) += i * 72;
        require(canvas.draw(field, pose, h, !i, nullptr, true), "upright shaded field");
    }
    g.resize(768);
    m.resize(768);
    for (int y : {200, 330}) {
        require(canvas.row(y, g.data(), m.data(), g.size()) == Code::Ok, "falloff row");
        for (int x = 300; x < 768; ++x)
            require(m[x] && std::abs(g[x] - (y == 200 ? 0 : 150)) <= 3, "upright seam");
    }
}

// A side-lit portrait field has a near-linear gradient at the advancing
// edge. Check both even paper and a horizontal stroke across six joins.
static void linearEdgeLight() {
    auto budget = std::make_shared<Budget>(Limits{});
    MemoryCanvas canvas(budget);
    cv::Mat field(440, 752, CV_8U);
    const auto turn = rawToWork(752, 440, Rotation::CounterClockwise90, 440, 752);
    for (int y = 0; y < field.rows; ++y) {
        const double t = std::max(0., ((y + .5) / field.rows - .655) / .32);
        field.row(y).setTo(std::round(160 * (1 - .32 * t)));
    }
    field.col(450).setTo(0);
    for (int i = 0; i < 7; ++i) {
        auto pose = turn;
        pose(0, 2) += i * 70;
        require(canvas.draw(field, pose, cv::Matx33d::eye(), !i, nullptr, true, false, true),
                "side-lit field");
    }
    std::vector<uint8_t> g(860), m(860);
    for (int y : {301, 372}) {
        require(canvas.row(y, g.data(), m.data(), g.size()) == Code::Ok, "side-lit row");
        for (int x = 300; x < 860; ++x)
            require(m[x] && std::abs(g[x] - (y == 301 ? 0 : 160)) <= 4, "side-lit seam");
    }
}

// Simulate alternating block heights and a faint printed rule touching
// the margin. Inspect the final mask after lossless tile compression.
static void paperOutline() {
    auto budget = std::make_shared<Budget>(Limits{});
    MemoryCanvas canvas(budget);
    const auto id = cv::Matx33d::eye();
    for (int i = 0; i < 8; ++i) {
        cv::Mat strip(144, 72, CV_8U, cv::Scalar(190));
        if (i == 2) {
            strip.row(3).setTo(0);
            strip.col(30).setTo(122);
        }
        auto pose = id;
        pose(0, 2) = i * 72 - 30;
        pose(1, 2) = 124 + (i % 2) * 11;
        require(canvas.draw(strip, pose, id, !i, nullptr, true), "edge input");
    }
    auto b = canvas.bounds();
    require(b.width == 576 && b.height == 155, "edge fixture bounds");
    const size_t area = b.width * b.height;
    std::vector<uint8_t> p(area), m(area), row(b.width), mask(b.width);
    canvas.compact();
    canvas.finishEdges();
    require(canvas.preview(b.width, b.height, p.data(), m.data(), area) == Code::Ok, "edge preview");
    for (int y = 0; y < b.height; ++y) {
        require(canvas.row(y, row.data(), mask.data(), b.width) == Code::Ok, "edge row");
        for (int x = 0; x < b.width; ++x) {
            const int k = y * b.width + x, top = ((x / 72) % 2) * 11;
            require(m[k] == mask[x] && p[k] == row[x], "preview/original edge mismatch");
            require(!mask[x] || (y >= top && y < top + 144), "invented coverage");
            if (y >= 32 && y < 144 - 32)
                require(mask[x], "content cropped");
        }
    }
    require(m[3 * b.width + 180] && !p[3 * b.width + 180] && m[174] && p[174] == 122,
            "border ink removed");
    require(!m[3 * b.width + 320] && !m[151 * b.width + 385], "staircase remains");
    canvas.clear();
    cv::Mat plain(128, 128, CV_8U, cv::Scalar(160));
    require(canvas.draw(plain, id, id, true) && canvas.row(0, row.data(), mask.data(), b.width) == Code::Ok
                && mask[0] && row[0] == 160, "stale edge mask");
}

static void dimUprightPaper() {
    MemoryCanvas canvas(std::make_shared<Budget>(Limits{}));
    const auto id = cv::Matx33d::eye();
    const auto rotate = rawToWork(640, 480, Rotation::CounterClockwise90, 480, 640);
    cv::Mat paper(480, 640, CV_8U, cv::Scalar(80));
    paper.col(49).setTo(0);
    paper.col(120).setTo(255);
    paper.col(330).setTo(40);
    std::vector<uint8_t> row(480), mask(480);
    auto sample = [&](int x) {
        require(canvas.row(639 - x, row.data(), mask.data(), 480) == Code::Ok && mask[300],
                "upright tone row");
        return row[300];
    };
    require(canvas.draw(paper, rotate, id, true, nullptr, true, true), "dim paper");
    require(sample(400) >= 190 && sample(400) <= 220 && sample(49) == 0 &&
            sample(120) == 255 && sample(330) < 120, "paper highlight or ink lost");
    canvas.clear();
    require(canvas.draw(paper, rotate, id, true, nullptr, true) && sample(400) == 80,
            "brightening leaked to another camera");
    canvas.clear();
    paper.setTo(229);
    require(canvas.draw(paper, rotate, id, true, nullptr, true, true) && sample(400) == 229,
            "bright paper overexposed");
    canvas.clear();
    paper.setTo(5);
    require(canvas.draw(paper, rotate, id, true, nullptr, true, true) && sample(400) == 5,
            "unlit frame amplified");
}

// A step across a curved page can magnify the upper and lower rows
// differently from the along-scan axis. Count committed frames AND measure
// the same printed points on both sides of the advancing seam.
static void uprightFold(int change, double sx, double sy, double yaw, double rise) {
    using H = cv::Matx33d;
    using P = cv::Point2d;
    constexpr int count = 61, w = 640, h = 480;
    Engine engine(Engine::ImageOnly{});
    auto c = config(w, h);
    auto k = std::make_shared<Calibration>(*c.calibration);
    k->rotation = c.rotation = Rotation::CounterClockwise90;
    c.calibration = k;
    c.motionAwareSelection = c.metricPaperMotion = c.hybridMotion = c.uprightPaper = true;
    c.brightenPaper = true;
    cv::Mat paper(900, 3300, CV_8U, cv::Scalar(116));
    cv::RNG random(3209);
    for (int y = 175; y <= 765; y += 130) {
        cv::line(paper, {0, y}, {3299, y}, cv::Scalar(44), 3);
        for (int x = 25; x < 3200; x += 430) {
            std::string digits;
            for (int i = 0; i < 8; ++i)
                digits += char('0' + random.uniform(0, 2));
            cv::putText(paper, digits, {x, y + 82}, 0, 2.2, cv::Scalar(21), 5);
            cv::line(paper, {x - 16, y}, {x - 16, y + 130}, cv::Scalar(54), 3);
        }
    }
    auto capture = [&](unsigned i) {
        const double a = int(i) >= change ? yaw : 0.;
        const double u = int(i) >= change ? sx : 1., v = int(i) >= change ? sy : 1.;
        const double y = 450 + (int(i) >= change ? rise : 0.);
        return H(1, 0, 300 + i * 40, 0, 1, y, 0, 0, 1) *
               H(u * cos(a), v * sin(a), 0, -u * sin(a), v * cos(a), 0, 0, 0, 1) *
               H(1, 0, -240, 0, 1, -320, 0, 0, 1);
    };
    auto point = [](const H &m, P p) {
        const auto q = m * cv::Vec3d(p.x, p.y, 1);
        return P(q[0] / q[2], q[1] / q[2]);
    };
    std::vector<H> poses;
    auto scan = engine.beginScan(c, {[&](const Event &e) {
        if (e.kind == Event::Kind::Submitted)
            poses.push_back(H(e.rawToCanvas.data()) * H(0, -1, w - 1, 1, 0, 0, 0, 0, 1));
    }});
    require(scan.code == Code::Ok, "fold begin");
    for (int i = 0; i < count; ++i) {
        cv::Mat upright, raw;
        cv::warpPerspective(paper, upright, capture(i), {h, w},
                            cv::INTER_LINEAR | cv::WARP_INVERSE_MAP, cv::BORDER_REPLICATE);
        cv::rotate(upright, raw, cv::ROTATE_90_CLOCKWISE);
        require(engine.pushFrame(scan.scan, raw.data, w, h, raw.step, i, 16500 * i).accepted,
                "fold push");
    }
    engine.endScan(scan.scan);
    auto result = engine.wait(scan.scan);
    const auto d = result->counts();
    double worst = 0;
    for (unsigned i = 1; i < poses.size(); ++i) {
        const auto next = poses[i] * capture(i).inv() * capture(i - 1);
        for (int y : {120, 320, 520}) {
            const P p(450, y);
            worst = std::max(worst, cv::norm(point(poses[i - 1], p) - point(next, p)));
        }
    }
    std::cout << "upright fold " << change << " committed=" << d.committed
              << " recovered=" << d.wideRecovered << " worst=" << worst
              << " reason=" << result->reason() << std::endl;
    require(result->status() == Status::Complete && poses.size() == count &&
            d.committed == count && !d.unlocated && !d.inferenceBatches && !d.estimatedGaps,
            "fold lost tail");
    require(worst < 3., "fold seam split");
    engine.releaseResult(result);
}

// The first exposure of a gated sensor may be a vertical bright/dark
// boundary with no printed features. A clean start must not lose a frame.
static void gatedStart() {
    Engine engine(Engine::ImageOnly{});
    auto c = config(752, 440);
    auto k = std::make_shared<Calibration>(*c.calibration);
    k->rotation = c.rotation = Rotation::CounterClockwise90;
    c.calibration = k;
    c.diagnosticAcceptAll = false;
    c.uprightPaper = c.hybridMotion = c.metricPaperMotion = c.motionAwareSelection = true;
    c.checkInitialExposure = true;
    cv::Mat page(752, 2400, CV_8U, cv::Scalar(170));
    cv::RNG random(205);
    for (int y = 63; y < page.rows; y += 98)
        for (int x = 6; x < 2150; x += 203)
            cv::putText(page, std::to_string(random.uniform(1000, 9999)), {x, y},
                        0, 1.7, cv::Scalar(30), 4);
    for (int mode : {0, 1, 2, 3, 4, 5, 6, 7, 8, 9}) {
        std::vector<uint64_t> selected;
        auto scan = engine.beginScan(c, {[&](const Event &e) {
            if (e.kind == Event::Kind::Selected)
                selected.push_back(e.sequence);
        }});
        require(scan.code == Code::Ok, "gated start");
        const int count = (mode == 3 || mode == 8) ? 1 : 64;
        for (int i = 0; i < count; ++i) {
            cv::Mat image = page(cv::Rect(i * 24, 0, 440, 752)).clone(), raw;
            if (mode == 9 && !i) {
                image.colRange(0, 422).setTo(23);
                image.colRange(422, 440).setTo(161);
                image.rowRange(120, 168).colRange(422, 440).setTo(42);
            } else if ((mode == 7 || mode == 8) && !i) {
                // A gated readout with only the last few columns lit.
                // An equally bright stripe inside a dark page is real ink.
                image.convertTo(image, CV_8U, .2);
                const int end = mode == 7 ? image.cols : image.cols / 2;
                for (int x = end - 22; x < end; ++x)
                    image.col(x).setTo(50 + (x - end + 22) * 5);
            } else if (mode == 6 && !i) {
                image.colRange(0, 305).setTo(24);
            } else if (mode == 4 && !i) {
                // Y07 starts with a partially illuminated readout and text
                // in the rest of the frame; its very next frame is clear.
                image.colRange(0, 105).setTo(12);
            } else if (mode == 5) {
                image.colRange(92, 102).setTo(12); // A printed vertical rule.
            } else if (mode > 0 && mode < 4 && i < 2) {
                image.setTo(3);
                image.colRange(mode == 2 ? 370 : 125, 440).setTo(mode == 2 ? 36 : 145);
            }
            cv::rotate(image, raw, cv::ROTATE_90_CLOCKWISE);
            require(engine.pushFrame(scan.scan, raw.data, 752, 440, raw.step,
                                     400 + i, i * 13333LL).accepted, "gated push");
        }
        engine.endScan(scan.scan);
        auto result = engine.wait(scan.scan);
        const auto d = result->counts();
        require(result->status() == Status::Complete && d.committed == d.selected && !d.unlocated &&
                d.received == d.selected + d.filtered && !selected.empty(), "gated lost result");
        const unsigned deferred[] = {0, 2, 2, 1, 1, 0, 1, 1, 0, 1};
        require(d.startupCandidates == deferred[mode] &&
                selected.front() == (mode == 3 ? 400u : 400u + deferred[mode]), "wrong first anchor");
        engine.releaseResult(result);
    }
}

static void nativeContactStart() {
    using H = cv::Matx33d;
    Engine engine(Engine::ImageOnly{});
    auto c = config(160, 192);
    c.diagnosticAcceptAll = false;
    c.uprightPaper = c.motionAwareSelection = c.metricPaperMotion = c.hybridMotion = true;
    c.checkInitialExposure = c.liftDarkPaper = true;
    cv::Mat page(420, 2200, CV_8U, cv::Scalar(218));
    cv::RNG rng(127);
    for (int y = 40; y < page.rows; y += 53)
        for (int x = 0; x < page.cols; x += 130)
            cv::putText(page, std::to_string(rng.uniform(1000, 9999)), {x, y},
                        0, 1.15, cv::Scalar(22), 2, cv::LINE_AA);
    // A fixed oblique view produces repeated apparent magnification as
    // paper passes under the tip, not a succession of independent folds.
    for (int mode : {0, 1, 2}) {
        std::vector<uint64_t> selected;
        auto scan = engine.beginScan(c, {[&](const Event &ev) {
            if (ev.kind == Event::Kind::Selected) selected.push_back(ev.sequence);
        }});
        require(scan.code == Code::Ok, "native contact begin");
        const int count = mode == 2 ? 1 : 79;
        for (int i = 0; i < count; ++i) {
            cv::Mat f;
            if (mode && i == 0) {
                f = cv::Mat(192, 160, CV_8U, cv::Scalar(255));
                cv::rectangle(f, {0, 10, 30, 105}, cv::Scalar(20), 4);
            } else {
                const auto map = H(1, 0, 160 + i * 19, 0, 1, 213, 0, 0, 1) *
                                 H(1, 0, 0, 0, 1, 0, .0016, 0, 1) *
                                 H(1, 0, -80, 0, 1, -96, 0, 0, 1);
                cv::warpPerspective(page, f, map, {160, 192}, cv::INTER_LINEAR | cv::WARP_INVERSE_MAP);
            }
            require(engine.pushFrame(scan.scan, f.data, 160, 192, f.step, 100 + i, i * 10200LL).accepted,
                    "native contact ingress");
        }
        engine.endScan(scan.scan);
        auto result = engine.wait(scan.scan);
        const auto d = result->counts();
        const auto bounds = result->bounds();
        std::cout << "contact mode=" << mode << " com=" << d.committed << " sel=" << d.selected
                  << " bounds=" << bounds.width << "x" << bounds.height << " " << result->reason() << std::endl;
        require(result->status() == Status::Complete && !d.unlocated && d.committed == d.selected &&
                d.received == d.filtered + d.selected && !selected.empty(), "native contact incomplete");
        require(d.startupCandidates == (mode ? 1u : 0u) &&
                selected.front() == (mode == 1 ? 101u : 100u), "native contact anchor");
        if (mode != 2)
            require(d.committed >= 70 && bounds.width > 1500 && bounds.width < 1750 &&
                    bounds.height < 280, "native contact accumulated scale");
        engine.releaseResult(result);
    }
}

static void nativeContactLong() {
    using H = cv::Matx33d;
    Engine engine(Engine::ImageOnly{});
    auto c = config(160, 192);
    c.diagnosticAcceptAll = false;
    c.uprightPaper = c.motionAwareSelection = c.metricPaperMotion = c.hybridMotion = c.liftDarkPaper = true;
    // Long, separated numbers. A wide white margin leaves only a few
    // strokes in common at some seams. Include constant and changing yaw.
    for (int mode : {0, 1, 2, 3}) {
        cv::Mat page(440, 3800, CV_8U, cv::Scalar(228));
        cv::RNG rng(42);
        for (int y = 70; y < 420; y += 60) {
            if (mode != 3)
                cv::line(page, {0, y - 30}, {page.cols - 1, y - 30}, cv::Scalar(128), 2);
            for (int x = 10; x < 3600; x += 179) {
                cv::putText(page, std::to_string(rng.uniform(1000, 9999)), {x, y + 10}, 0,
                            .88, cv::Scalar(20), 2, cv::LINE_AA);
                if (mode != 3)
                    cv::line(page, {x - 8, 0}, {x - 8, page.rows - 1}, cv::Scalar(120), 2);
            }
        }
        auto scan = engine.beginScan(c, {});
        require(scan.code == Code::Ok, "long contact begin");
        for (int i = 0; i < 150; ++i) {
            const double a = mode == 2 ? .12 : .06 * std::sin(i * .08) + .0004 * i;
            auto map = H(cos(a), -sin(a), 150 + i * 19, sin(a), cos(a), 220 + 15 * sin(i * .048), 0, 0, 1) *
                       H(1, 0, 0, 0, 1, 0, mode ? .001 : 0., 0, 1) * H(1, 0, -80, 0, 1, -96, 0, 0, 1);
            cv::Mat frame;
            cv::warpPerspective(page, frame, map, {160, 192}, cv::INTER_LINEAR | cv::WARP_INVERSE_MAP);
            for (int y = 0; y < frame.rows; ++y)
                for (int x = 0; x < frame.cols; ++x) {
                    const double dx = (x - 100.) / 60., dy = (y - 89.) / 110.;
                    auto &v = frame.at<uint8_t>(y, x);
                    v = cv::saturate_cast<uint8_t>(v * (1 - .19 * dy * dy - .06 * dx * dx));
                }
            require(engine.pushFrame(scan.scan, frame.data, 160, 192, frame.step, 100 + i, i * 10200LL).accepted,
                    "long contact ingress");
        }
        engine.endScan(scan.scan);
        auto result = engine.wait(scan.scan);
        const auto d = result->counts();
        const auto b = result->bounds();
        require(result->status() == Status::Complete && d.committed == 150 && !d.unlocated &&
                !d.estimatedGaps && !d.missingLinks && std::abs(b.width - 2991) < 35 && b.height < 285,
                "long contact lost ink or drifted");
        if (mode == 0) {
            // Locate the centre rule independently of the moving outer
            // silhouette. Sample the unprinted margin along its shoulder.
            std::vector<uint8_t> row(b.width), mask(b.width);
            std::vector<int> best(b.width, 256 * 40), line(b.width);
            unsigned jumps = 0, paper = 0;
            for (int y = 104; y <= 136; ++y) {
                require(result->readRow(y, row.data(), mask.data(), row.size()) == Code::Ok, "long contact row");
                for (int x = 80; x < b.width - 120; x += 18) {
                    int sum = 0;
                    for (int k = x; k < x + 40; ++k)
                        sum += row[k];
                    if (sum < best[x]) {
                        best[x] = sum;
                        line[x] = y;
                    }
                }
                if (y == 110)
                    for (int x = 80; x < b.width - 80; ++x)
                        if (mask[x] && mask[x - 1] && row[x] > 180 && row[x - 1] > 180) {
                            ++paper;
                            jumps += std::abs(row[x] - row[x - 1]) > 4;
                        }
            }
            std::vector<int> heights;
            for (int x = 80; x < b.width - 120; x += 18)
                heights.push_back(line[x]);
            std::sort(heights.begin(), heights.end());
            const auto spread = heights[heights.size() * 95 / 100] - heights[heights.size() / 20];
            require(spread <= 8 && paper > 2300 && jumps * 100 < 2 * paper, "long contact bend or banding");
        }
        engine.releaseResult(result);
    }
}

// A seam across the final zero used to create a second arc and a
// displaced stroke on the row below. Compare against the known paper.
static void digitShoulder() {
    constexpr int w = 440, h = 752, step = 64;
    cv::Mat page(h + 80, w + 160, CV_8U, cv::Scalar(198));
    for (int i = 0; i < 10; ++i) {
        cv::putText(page, i % 2 ? "010101100" : "110010001", {197,54 + i * 74},
                    0, 1.65, cv::Scalar(21), 3, cv::LINE_AA);
        cv::line(page, {132,64 + i * 74}, {516,64 + i * 74}, cv::Scalar(99), 2);
    }
    for (const auto shift : std::vector<cv::Point>{{0,0}, {9,0}, {-9,0}, {14,0}, {-14,0},
            {18,0}, {-18,0}, {22,0}, {-22,0}, {26,0}, {-26,0}, {4,22}, {4,-22}, {4,26}, {4,-26}}) {
        const int margin = shift.y ? 40 : 0;
        MemoryCanvas canvas(std::make_shared<Budget>(Limits{}));
        for (int i = 0; i < 2; ++i) {
            cv::Mat raw;
            cv::rotate(page(cv::Rect(32 + i * (step - shift.x), margin + i * shift.y, w, h)), raw, cv::ROTATE_90_CLOCKWISE);
            auto pose = rawToWork(h, w, Rotation::CounterClockwise90, w, h);
            pose(0,2) += step * i;
            require(canvas.draw(raw, pose, cv::Matx33d::eye(), !i, nullptr, true,
                                false, true, false, true), "digit overlap");
        }
        std::vector<uint8_t> row(w + step), mask(w + step);
        int errors = 0, ink = 0;
        for (int y = margin; y < h - margin; ++y) {
            require(canvas.row(y, row.data(), mask.data(), row.size()) == Code::Ok, "digit row");
            for (int x = w; x < w + 10; ++x) {
                const int v = page.at<uint8_t>(y + margin, x + 32);
                ink += v < 100;
                errors += !mask[x] || std::abs(v - row[x]) > 60;
            }
        }
        require(ink > 1500 && errors < 40, "digit split at advancing seam");
    }
}

// One dark rule alone cannot establish a row. Faint shared texture
// above and below it should survive illumination changes and perspective.
static void paperFibreFit() {
    cv::RNG rng(7853);
    for (bool compact : {false, true}) {
        const int w = compact ? 80 : 160, h = compact ? 144 : 120;
        const int dx = compact ? 13 : 27;
        cv::Mat page(h, w + dx, CV_8U);
        rng.fill(page, cv::RNG::NORMAL, 84, 4);
        cv::line(page, {w - 7,0}, {w - 7,h-1}, cv::Scalar(26), 3);
        auto a = page.colRange(0, w).clone(), b = page.colRange(dx, dx+w).clone();
        b += 23;
        PaperLink link;
        require(ImageMotion::measureFibres(b,a,link) && link.count >= 6 &&
                std::abs(link.local(0,2)-dx) < .5, "weak texture lost at rule");
        require(!ImageMotion::measureFibres(a,a,link), "static texture invented motion");
        page.setTo(81);
        cv::line(page, {w-7,0}, {w-7,h-1}, cv::Scalar(26), 3);
        require(!ImageMotion::measureFibres(page.colRange(dx,dx+w),page.colRange(0,w),link),
                "isolated rule invented motion");
        for (int x = 0; x < page.cols; x += 10)
            cv::line(page, {x,0}, {x,h-1}, cv::Scalar(57), 2);
        require(!ImageMotion::measureFibres(page.colRange(dx,dx+w),page.colRange(0,w),link),
                "repeating stripe accepted");
    }
}

static void seamAudit() {
    // The identity pose advances along sensor X, as on the native contact crop.
    const auto id = cv::Matx33d::eye();
    for (int mode : {0,1,2,3}) {
        MemoryCanvas canvas(std::make_shared<Budget>(Limits{}));
        cv::Mat a(140,160,CV_8U,cv::Scalar(216));
        for (int y=0; y<140; y+=20)
            a.rowRange(y,y+10).setTo(45);
        auto next = mode==0 ? a.clone() : mode==1 ? cv::Mat(140,160,CV_8U,cv::Scalar(45))
                                                 : cv::Mat(255-a);
        // True printed checkerboard transitions at the join agree in
        // the overlapping part, unlike an entirely misregistered strip.
        if (mode == 3)
            a.colRange(43,160).copyTo(next.colRange(0,117));
        require(canvas.draw(a,id,id,true,nullptr,false,false,false,true), "audit initial");
        auto step = id;
        step(0,2)=43;
        require(canvas.draw(next,step,id,false,nullptr,false,false,false,true), "audit next");
        require(canvas.suspectSeams() == unsigned(mode==2), "missed tear or false rule alert");
        canvas.clear();
        require(!canvas.suspectSeams(), "seam warning leaked");
    }
}

static void contactDensity() {
    cv::Mat field(192, 200, CV_8U);
    cv::RNG rng(36);
    rng.fill(field, cv::RNG::UNIFORM, 12, 225);
    for (int motion : {16, 28}) {
        Selection selector;
        auto pick = [&](int dx) {
            return selector.acceptMotion(field(cv::Rect(dx,0,160,192)), nullptr, nullptr,
                                         nullptr, {}, nullptr, nullptr, true);
        };
        require(pick(0), "first contact");
        require(pick(motion) == (motion == 28), "contact overlap radius");
        if (motion == 16)
            require(selector.motionTail() && pick(32), "endpoint or accumulated travel lost");
    }
}

static void nonPaperTail() {
    // Smooth dark area with a single broad border; no printed strokes.
    cv::Mat edge(192, 160, CV_8U, cv::Scalar(36));
    edge.colRange(0, 45).setTo(201);
    require(darkUnprintedEdge(edge), "edge at lift not recognized");
    cv::putText(edge, "0101", {6, 100}, 0, 1.6, cv::Scalar(204), 4);
    require(!darkUnprintedEdge(edge), "dark printed content mistaken for a lift");
    edge.setTo(205);
    require(!darkUnprintedEdge(edge), "white gutter mistaken for a lift");
    edge.setTo(18);
    require(!darkUnprintedEdge(edge), "covered lens mistaken for a lift");
}

static void repeatedExposure() {
    constexpr int width = 360, height = 640;
    MemoryCanvas canvas(std::make_shared<Budget>(Limits{}));
    cv::Mat light(width, height, CV_8U);
    const auto turn = rawToWork(height, width, Rotation::CounterClockwise90, width, height);
    for (int i = 0; i < 5; ++i) {
        light.setTo(143);
        light.col(250).setTo(8);
        auto pose = turn;
        pose(0, 2) += 42 * i;
        require(canvas.draw(light, pose, turn, !i, nullptr, true, false, false, false, true, true),
                "print exposure draw");
    }
    const int n = width + 4 * 42;
    std::vector<uint8_t> row(n), mask(n);
    for (int y : {220, height - 251}) {
        require(canvas.row(y, row.data(), mask.data(), n) == Code::Ok, "print exposure row");
        for (int x = width - 30; x < n; ++x)
            require(mask[x] && std::abs(int(row[x]) - row[width - 31]) <= 2,
                    "repeated contrast adjustment at overlap");
    }
}

static void contactCorner() {
    const auto unit = cv::Matx33d::eye();
    for (bool wedge : {false, true}) {
        MemoryCanvas canvas(std::make_shared<Budget>(Limits{}));
        cv::Mat image(192, 160, CV_8U, cv::Scalar(190));
        image.colRange(78, 85).setTo(0);
        for (int y = 0; y < 80; ++y)
            image.row(y).colRange(120 + (wedge ? y / 2 : 0), 160).setTo(0);
        for (int i = 0; i < 3; ++i) {
            auto pose = unit;
            pose(0, 2) = i * 22;
            require(canvas.draw(image, pose, unit, !i, nullptr, false, false, false, true),
                    "corner paint");
            canvas.compact();
            auto b = canvas.bounds();
            std::vector<uint8_t> g(b.width), m(b.width);
            require(canvas.row(20, g.data(), m.data(), g.size()) == Code::Ok &&
                    m[80] == 255 && g[80] == 0 && m[140] == 255 &&
                    (wedge && i ? g[140] > 110 : g[140] == 0) &&
                    g.back() == 0 && m.back() == 255, "corner replacement or lost ink");
        }
    }
}

static void contactTable() {
    auto cell = [](int x, int y, bool second, bool cross) {
        cv::Mat frame(144, 80, CV_8U, cv::Scalar(230));
        frame.col(x).setTo(55);
        if (second) frame.col(x - 24).setTo(55);
        if (cross) {
            for (int row : {40, 106})
                frame.row(row + y).setTo(135);
        }
        return frame;
    };
    PaperLink step;
    const auto now = cell(60, 0, false, true);
    const auto previous = cell(77, 2, false, true);
    require(ImageMotion::measureTable(now, previous, step), "border near right edge");
    require(step.translation && !step.count && std::abs(step.local(0, 2) - 17) < .1 &&
            std::abs(step.local(1, 2) - 2) < .1, "measured table displacement");
    for (int d : {-1, 1}) {
        cv::Mat shifted;
        cv::addWeighted(cell(77, 9*d, false, true), .35, cell(77, 10*d, false, true), .65, 0, shifted);
        require(ImageMotion::measureTable(now, shifted, step) && step.local(1,2)*d>9.5 &&
                step.local(1,2)*d<10, "lost subpixel border at search boundary");
    }
    require(!ImageMotion::measureTable(previous, now, step), "reverse border");
    require(!ImageMotion::measureTable(cell(60, 0, false, false), cell(77, 0, false, false), step),
            "border alone cannot establish vertical displacement");
    require(!ImageMotion::measureTable(cell(60, 0, true, true), cell(77, 2, true, true), step),
            "competing vertical borders");
    auto conflicting = now.clone();
    conflicting.rowRange(54, 94).setTo(230);
    conflicting.col(51).rowRange(54, 94).setTo(55);
    require(!ImageMotion::measureTable(conflicting, previous, step), "border changes column");
    require(!ImageMotion::measureTable(now, cell(77, 14, false, true), step),
            "transverse motion outside verified range");
    auto periodic = cell(60, 0, false, false), other = cell(77, 0, false, false);
    for (int y = 4; y < periodic.rows; y += 8) {
        periodic.row(y).setTo(135);
        other.row(y).setTo(135);
    }
    require(!ImageMotion::measureTable(periodic, other, step), "ambiguous horizontal pitch");
}

// Simulate a lamp gradient across a single blank overlap. A real mark,
// a missing source sample, a speed change or a missing far side must not
// lead to an invented join.
static void shadedContactGap() {
    for (int mode : {0, 1, 2, 3, 4}) {
        ImageMotion motion;
        auto budget = std::make_shared<Budget>(Limits{});
        cv::Mat page(144, 360, CV_8U, cv::Scalar(225));
        cv::RNG rng(56);
        for (int x = 0; x < page.cols; x += 8)
            for (int y = 6; y < 136; y += 15) {
                const int offset = rng.uniform(0, 8);
                cv::rectangle(page, {x, y + offset, 5, 6}, cv::Scalar(rng.uniform(10, 130)), -1);
            }
        page.colRange(84, 152).setTo(225);
        if (mode == 2) page.col(105).setTo(125);
        std::vector<FramePtr> held;
        for (int i = 0; i < (mode == 4 ? 9 : 13); ++i) {
            auto f = std::make_shared<Frame>();
            f->budget = budget;
            ++budget->frameCount;
            f->width = 160;
            f->height = 192;
            f->index = i;
            f->sequence = i + (mode == 1 && i >= 7);
            f->timestamp = 10000 * i;
            f->model.allocate(80 * 144, budget, budget->frames);
            const int start = 12 * i + (mode == 3 && i > 7 ? 4 * (i - 7) : 0);
            auto m = f->thumbnail();
            page(cv::Rect(start, 0, 80, 144)).copyTo(m);
            for (int y = 0; y < m.rows; ++y)
                for (int x = 0; x < m.cols; ++x) {
                    const int shade = (y - 72) * (y - 72) / 55 + (x - 40) * (x - 40) / 100;
                    auto &v = m.at<uint8_t>(y, x);
                    v = std::max(0, int(v) - shade);
                }
            motion.observe(*f, true);
            if (i < 7) continue;
            held.push_back(f);
            if (ImageMotion::finishGap(held)) break;
        }
        const auto &link = *held.front()->links;
        require(link.estimated == (mode == 0), "shaded blank admission");
        if (link.estimated)
            require(!link.ambiguous && std::abs(link.adjacent.local(0, 2) - 12.) < .75,
                    "shaded blank distance");
    }
}

// Contact fields lose almost all corners in a wide gutter. A moving
// sheet can also have a weaker signal than a stationary sensor pattern.
static void contactTransitions() {
    auto budget = std::make_shared<Budget>(Limits{});
    auto observe = [&](ImageMotion &motion, const cv::Mat &m, unsigned i) {
        Frame f{};
        f.budget = budget;
        ++budget->frameCount;
        f.width = 160;
        f.height = 192;
        f.index = i;
        f.sequence = i + 10;
        f.timestamp = i * 10150;
        f.model.allocate(80 * 144, budget, budget->frames);
        m.copyTo(f.thumbnail());
        motion.observe(f, true);
        return f.links;
    };
    cv::RNG rng(1567);
    cv::Mat pattern(144, 80, CV_32F), page(144, 128, CV_32F);
    rng.fill(pattern, cv::RNG::NORMAL, 0, 6);
    rng.fill(page, cv::RNG::NORMAL, 210, 5);
    for (int shift : {0, 13}) {
        ImageMotion motion;
        for (int i = 0; i < 3; ++i) {
            cv::Mat frame, noisy = pattern + page(cv::Rect(i * shift, 0, 80, 144));
            noisy.convertTo(frame, CV_8U);
            auto link = observe(motion, frame, i);
            if (i && shift)
                require(!link->ambiguous && link->texture && !link->estimated &&
                        std::abs(link->adjacent.local(0, 2) - shift) < .6, "contact paper travel");
            if (i && !shift)
                require(link->ambiguous || cv::norm(link->adjacent.local - cv::Matx33d::eye()) < .10,
                        "fixed sensor pattern invented travel");
        }
    }
    // Steep travel in both directions through a sparse paper margin.
    // The fixed column pattern must not win over the moving fibres.
    for (int sign : {-1, 1}) {
        ImageMotion oblique;
        cv::Mat fibres(300, 260, CV_32F), sensor(1, 80, CV_32F);
        rng.fill(fibres, cv::RNG::NORMAL, 202, 5);
        rng.fill(sensor, cv::RNG::NORMAL, 0, 5);
        const auto columns = cv::repeat(sensor, 144, 1);
        for (int i = 0; i < 12; ++i) {
            cv::Mat frame, sample = fibres(cv::Rect(i * 14, sign > 0 ? i * 11 : 132 - i * 11, 80, 144)) + columns;
            sample.convertTo(frame, CV_8U);
            auto link = observe(oblique, frame, i);
            if (!i)
                continue;
            require(!link->ambiguous && !link->estimated, "contact diagonal missing");
            auto q = link->adjacent.local * cv::Vec3d(40, 72, 1);
            require(std::abs(q[0] / q[2] - 54) < .65 && std::abs(q[1] / q[2] - 72 - 11 * sign) < .65,
                    "contact diagonal displacement");
        }
    }
    ImageMotion motion;
    const int positions[] = {38, 32, 28, 27, 27, 27, 28, 31};
    const int heights[] = {18, 18, 18, 18, 18, 19, 24, 35};
    for (unsigned i = 0; i < 8; ++i) {
        cv::Mat frame(144, 80, CV_8U, cv::Scalar(221));
        const int x = positions[i], y = heights[i];
        const cv::Point tip[] = {{x, y}, {x - 6, y + 12}, {x + 6, y + 12}};
        cv::fillConvexPoly(frame, tip, 3, cv::Scalar(25));
        cv::line(frame, {x, y + 12}, {x, 143}, cv::Scalar(25), 3);
        auto link = observe(motion, frame, i);
        if (i >= 4) {
            require(!link->ambiguous && link->textureSpan && !link->estimated, "arrow lift unsupported");
            require(std::abs(link->adjacent.local(0, 2) - (positions[i - 1] - x)) < .6 &&
                    std::abs(link->adjacent.local(1, 2) - (heights[i - 1] - y)) < .6, "arrow lift displacement");
        }
    }
    cv::Mat blank(144, 80, CV_8U, cv::Scalar(212));
    require(observe(motion, blank, 8)->ambiguous, "unobserved tail accepted");
}

// A fast pass over a table can leave every adjacent pair measurable
// while two-step corner matches are sparse. Only independent texture
// evidence may fill the deficit, including when checking a shorter prefix.
static void contactSparseWindow(bool full) {
    auto budget = std::make_shared<Budget>(Limits{});
    cv::Mat sheet(144, 512, CV_8U);
    cv::RNG rng(827);
    rng.fill(sheet, cv::RNG::NORMAL, 209, 5);
    for (int x = 50; x < sheet.cols; x += 120)
        cv::line(sheet, {x, 0}, {x, 143}, cv::Scalar(90));
    for (int y : {35, 78, 121})
        sheet.row(y).setTo(135);
    for (int mode = 0; mode < 6; ++mode) {
        std::vector<FramePtr> frames;
        for (int i = 0; i < 32; ++i) {
            auto f = std::make_shared<Frame>();
            f->budget = budget;
            ++budget->frameCount;
            f->index = 24 + i;
            f->wholePaper = full;
            f->width = 160;
            f->height = 192;
            f->model.allocate(80 * f->thumbnailHeight(), budget, budget->frames);
            auto image = f->thumbnail();
            sheet(cv::Rect(i * 13, 0, 80, f->thumbnailHeight())).copyTo(image);
            if (mode == 1) image.setTo(214);
            if (i) {
                auto links = std::make_shared<PaperLinks>(budget);
                links->adjacent.translation = true;
                links->adjacent.local = cv::Matx33d(1, 0, mode == 2 ? 9 : 13, 0, 1, 0, 0, 0, 1);
                links->contactSpanPending = i >= 2 && mode != 3;
                links->estimated = mode == 4 && i % 2 == 0;
                links->ambiguous = mode == 5 && i == 12;
                f->links = links;
            }
            frames.push_back(f);
        }
        ImageMotion::SpanChecks checks;
        ImageMotion::Fallback reason;
        std::vector<Pose> poses;
        const bool complete = ImageMotion::propose(frames, poses, &reason, &checks);
        require(complete == (mode == 0), "contact sparse evidence");
        if (!complete) {
            require(reason == (mode == 5 ? ImageMotion::Fallback::MissingLink : ImageMotion::Fallback::Sparse),
                    "contact sparse failure reason");
            continue;
        }
        require(poses.size() == frames.size() &&
                std::count(checks.evidence.begin(), checks.evidence.end(), 1) == 15,
                "contact sparse verification did not stop at quorum");
        const auto previous = checks.evidence;
        std::vector<FramePtr> suffix(frames.begin() + 7, frames.end());
        require(ImageMotion::propose(suffix, poses, &reason, &checks) && checks.evidence == previous,
                "overlap evidence counted against a different pair");
    }
}

// A fixed oblique view changes the apparent scale of successive frames.
// The paper itself has not folded. Exercise both signs across two seams.
static void rotatedPerspective(int width, int height, double perspective) {
    using H = cv::Matx33d;
    auto c = config(width, height);
    auto k = std::make_shared<Calibration>(*c.calibration);
    c.rotation = k->rotation = Rotation::CounterClockwise90;
    c.calibration = k;
    c.uprightPaper = c.motionAwareSelection = c.hybridMotion = c.metricPaperMotion = true;
    c.diagnosticAcceptAll = false;
    Engine engine(Engine::ImageOnly{});
    cv::Mat sheet(2100, 2400, CV_8U, cv::Scalar(221));
    cv::RNG rng(6558);
    for (int y = 15; y < sheet.rows; y += 50) {
        for (int x = 0; x < sheet.cols - 154; x += 118) {
            cv::putText(sheet, std::to_string(rng.uniform(100, 9999)), {x + 5, y + 6},
                        0, .76, cv::Scalar(28), 2, cv::LINE_AA);
            cv::line(sheet, {x, y - 21}, {x, y + 29}, cv::Scalar(80));
        }
        cv::line(sheet, {0, y + 29}, {sheet.cols - 1, y + 29}, cv::Scalar(120));
    }
    double variation = 0;
    const auto scan = engine.beginScan(c, {[&](const Event &ev) {
        if (ev.kind != Event::Kind::Submitted)
            return;
        const H map(ev.rawToCanvas.data());
        auto project = [&](double x) {
            const auto v = map * cv::Vec3d(x, height * .5, 1);
            return cv::Point2d(v[0] / v[2], v[1] / v[2]);
        };
        variation = std::max(variation, std::abs(cv::norm(project(width) - project(0)) / width - 1));
    }});
    require(scan.code == Code::Ok, "tilt begin");
    for (int i = 0; i < 58; ++i) {
        const double a = .075 * sin(i * .06), t = 180. / height;
        const H map = H(cos(a), -sin(a), 160 + 28 * i, sin(a), cos(a), 1050, 0, 0, 1) *
                      H(1, 0, 0, 0, 1, 0, perspective, 0, 1) *
                      H(t, 0, -90, 0, t, -width * .5 * t, 0, 0, 1);
        cv::Mat field, raw;
        cv::warpPerspective(sheet, field, map, {height, width}, cv::INTER_LINEAR | cv::WARP_INVERSE_MAP);
        cv::rotate(field, raw, cv::ROTATE_90_CLOCKWISE);
        require(engine.pushFrame(scan.scan, raw.data, width, height, raw.step, i + 1, i * 10000LL).accepted,
                "tilt input");
    }
    engine.endScan(scan.scan);
    auto r = engine.wait(scan.scan);
    const auto counts = r->counts();
    require(r->status() == Status::Complete && counts.committed == 58 && !counts.estimatedGaps &&
            !counts.unlocated && variation < .10, "tilt lost frames or accumulated zoom");
    engine.releaseResult(r);
}

// The advancing strip may be less than a quarter as bright as the
// opposite edge. Correct the paper without losing ink or clipping whites.
static void obliqueLight() {
    const auto id = cv::Matx33d::eye();
    const penchat_scan::DarkPaperTone neutral{};
    for (int mode = 0; mode < 4; ++mode) {
        MemoryCanvas canvas(std::make_shared<Budget>(Limits{}));
        const int width = mode == 1 ? 160 : 640;
        const int height = mode == 1 ? 192 : 480;
        cv::Mat page(height, width, CV_8U);
        for (int y = 0; y < height; ++y)
            page.row(y).setTo(92 - 55 * y / height);
        page.col(width / 2).setTo(8);
        page.col(width / 2 + 2).setTo(255);
        auto draw = [&] {
            require(canvas.draw(page, id, id, true, mode == 2 ? &neutral : nullptr,
                                mode == 0, false, mode == 0, mode == 1, true), "shadow draw");
        };
        std::vector<uint8_t> row(width), mask(width);
        auto sample = [&](int y) {
            require(canvas.row(y, row.data(), mask.data(), width) == Code::Ok && mask[width / 2],
                    "shadow row");
        };
        draw();
        for (int y : {height / 3, height * 9 / 10}) {
            sample(y);
            require(row[width / 2 - 2] > 140 && row[width / 2 - 2] < 235 &&
                    row[width / 2] < 55 && row[width / 2 + 2] == 255, "shadow contrast");
        }
        for (int level : {5, 226}) {
            canvas.clear();
            page.setTo(level);
            draw();
            sample(height / 2);
            require(row[width / 2] == level, "stale gain or unlit paper");
        }
    }
}

// A fast two-step span can leave fewer than 40 columns in common.
// A table corner constrains both axes. A line alone cannot validate it.
static void narrowCornerSpan() {
    auto budget = std::make_shared<Budget>(Limits{});
    for (int mode = 0; mode < 4; ++mode) {
        cv::Mat page(144, 166, CV_8U, cv::Scalar(195));
        if (mode != 1)
            page.colRange(61, 65).setTo(38);
        if (mode != 2)
            page.rowRange(96, 99).setTo(52);
        std::vector<FramePtr> frames;
        for (int i = 0; i < 3; ++i) {
            auto f = std::make_shared<Frame>();
            f->budget = budget;
            ++budget->frameCount;
            f->index = i;
            f->width = 160;
            f->height = 192;
            f->model.allocate(80 * 144, budget, budget->frames);
            page(cv::Rect(22 * i, 0, 80, 144)).copyTo(f->thumbnail());
            if (i) {
                auto link = std::make_shared<PaperLinks>(budget);
                link->adjacent.translation = true;
                link->adjacent.local = cv::Matx33d(1, 0, mode == 3 ? 24 : 22, 0, 1, 0, 0, 0, 1);
                link->contactSpanPending = i == 2;
                f->links = link;
            }
            frames.push_back(f);
        }
        std::vector<Pose> poses;
        require(ImageMotion::propose(frames, poses) == (mode == 0), "narrow two-axis evidence");
    }
}

// A stationary rail is not a paper mark. A rule, a last character or a
// field without the optically verified rail must stay eligible.
static void provisionalPaperEnd() {
    cv::Mat raw(480, 640, CV_8U, cv::Scalar(72));
    require(!emptyPaperEndpoint(raw), "unidentified aperture");
    raw.colRange(0, 36).setTo(23);
    raw.colRange(8, 16).setTo(112);
    require(emptyPaperEndpoint(raw), "housing counted as paper");
    for (int x : {62, 320, 624}) {
        auto word = raw.clone();
        cv::putText(word, "s", {x, 220}, 0, .85, cv::Scalar(21), 3);
        require(!emptyPaperEndpoint(word), "last letter lost");
    }
    raw.rowRange(135, 137).setTo(35);
    require(!emptyPaperEndpoint(raw), "thin last rule lost");
}

static void transverseSeam() {
    constexpr int w = 752, h = 440, step = 43, count = 8;
    const auto turn = rawToWork(w, h, Rotation::CounterClockwise90, h, w);
    for (bool distort : {false, true}) {
        MemoryCanvas canvas(std::make_shared<Budget>(Limits{}));
        cv::Mat field(h, w, CV_8U, cv::Scalar(176));
        for (int y = 0; y < h; ++y) {
            const double t = std::max(0., (y - 315.) / 125.);
            for (int x : {39, 146, 385, 683}) {
                const int residual = distort ? int(std::round(12 * t * t)) : 0;
                const int centre = x + (x < 200 ? -residual : residual);
                field.row(y).colRange(centre - 2, centre + 3).setTo(20);
            }
        }
        for (int i = 0; i < count; ++i) {
            auto pose = turn;
            pose(0, 2) += i * step;
            require(canvas.draw(field, pose, cv::Matx33d::eye(), !i, nullptr, true,
                                false, true, false, true), "rim draw");
        }
        const int width = h + step * (count - 1);
        std::vector<uint8_t> row(width), mask(width);
        for (int x : {39, 146, 385, 683}) {
            std::vector<double> sum(width), mass(width);
            for (int d = -16; d <= 16; ++d) {
                require(canvas.row(w - 1 - x + d, row.data(), mask.data(), width) == Code::Ok, "rim row");
                for (int i = 0; i < width; ++i) {
                    const int ink = std::max(0, 135 - int(row[i]));
                    sum[i] += d * ink;
                    mass[i] += ink;
                }
            }
            for (int i = h; i < width; i += step) {
                require(mass[i] > 200 && mass[i - 1] > 200, "missing stroke");
                require(std::abs(sum[i] / mass[i] - sum[i - 1] / mass[i - 1]) < (distort ? 1. : .01),
                        "jump at advancing rim");
            }
        }
    }
}

// Crossing an empty gutter is allowed only with matching speed on both
// sides. A stationary rail does not substitute for the previous word.
static void fullFieldShortGap() {
    for (int mode = 0; mode < 4; ++mode) {
        ImageMotion motion;
        auto budget = std::make_shared<Budget>(Limits{});
        cv::Mat sheet(60, 360, CV_8U, cv::Scalar(180));
        cv::RNG seed(19);
        seed.fill(sheet, cv::RNG::UNIFORM, 45, 235);
        sheet.colRange(mode == 3 ? 96 : 112, 177).setTo(180);
        std::vector<FramePtr> held;
        for (int i = 0; i < 11; ++i) {
            auto f = std::make_shared<Frame>();
            f->index = i;
            f->wholePaper = true;
            f->width = 160;
            f->height = 120;
            f->budget = budget;
            ++budget->frameCount;
            f->storage.allocate(160 * 120, budget, budget->frames);
            f->model.allocate(80 * 60, budget, budget->frames);
            f->sequence = i + (mode == 1 && i >= 7);
            f->timestamp = 10000 * i;
            auto view = f->thumbnail();
            sheet(cv::Rect(16 * i + (mode == 2 && i > 7 ? 5 * (i - 7) : 0), 0, 80, 60)).copyTo(view);
            cv::resize(view, f->raw(), {160, 120});
            motion.observe(*f);
            if (i < 7) continue;
            held.push_back(f);
            if (ImageMotion::finishGap(held)) break;
        }
        const auto &l = *held.front()->links;
        require(l.estimated == (mode == 0), "full-field blank gap admission");
        if (l.estimated)
            require(!l.ambiguous && std::abs(l.adjacent.local(0, 2) - 16.) < .65, "full-field gap scale");
    }
}

// Start on the top of a table, then enter real text. Keep single taps
// reviewable. Dim ink must not be mistaken for a leading blank band.
static void leadingPaperRule() {
    Engine e(Engine::ImageOnly{});
    auto c = config(160, 192);
    c.motionAwareSelection = c.hybridMotion = c.metricPaperMotion = c.uprightPaper = true;
    c.diagnosticAcceptAll = false;
    c.liftDarkPaper = true;
    for (int mode : {0, 1, 2, 3}) {
        std::vector<unsigned> selected;
        auto scan = e.beginScan(c, {[&](const Event &ev) {
            if (ev.kind == Event::Kind::Selected)
                selected.push_back(ev.sequence);
        }});
        require(scan.code == Code::Ok, "margin begin");
        const int total = (mode == 0 || mode == 3) ? 22 : 1;
        for (int i = 0; i < total; ++i) {
            cv::Mat f(192, 160, CV_8U, cv::Scalar(mode == 2 ? 38 : 214));
            f.rowRange(0, 48).setTo(mode == 2 ? 16 : 43);
            if (mode == 3) {
                // Stationary binding shadow and outer vertical page edge.
                f.setTo(214);
                f.colRange(0, 32).setTo(62);
                f.colRange(144, 149).setTo(55);
            }
            if (mode != 1 && i == total - 1)
                cv::putText(f, "Ax", {95, 124}, 0, 1., cv::Scalar(6), 3);
            require(e.pushFrame(scan.scan, f.data, f.cols, f.rows, f.step, 100 + i,
                                i * 10160LL).accepted, "margin input");
        }
        e.endScan(scan.scan);
        auto r = e.wait(scan.scan);
        auto d = r->counts();
        require(d.committed == 1 && d.filtered + d.selected == d.received && !d.unlocated &&
                selected.size() == 1 && selected.front() == unsigned(99 + total), "margin lost first text");
        e.releaseResult(r);
    }
}

// Project a printed rule through the reported transforms. A strong
// diagonal sweep is not the reading axis of the table.
static void diagonalPrint() {
    using H = cv::Matx33d;
    Engine e(Engine::ImageOnly{});
    auto c = config(640, 360);
    c.motionAwareSelection = c.hybridMotion = c.metricPaperMotion = c.uprightPaper = true;
    c.diagnosticAcceptAll = false;
    auto k = std::make_shared<Calibration>(*c.calibration);
    k->rotation = c.rotation = Rotation::CounterClockwise90;
    c.calibration = k;
    cv::Mat sheet(2100, 1400, CV_8U, cv::Scalar(220));
    cv::RNG random(6558);
    for (int y = 15; y < sheet.rows; y += 50) {
        for (int x = 0; x < sheet.cols - 154; x += 118) {
            cv::putText(sheet, std::to_string(random.uniform(100, 9999)), {x + 5, y + 6}, 0, .76,
                        cv::Scalar(28), 2, cv::LINE_AA);
            cv::line(sheet, {x, y - 21}, {x, y + 29}, cv::Scalar(80));
        }
        cv::line(sheet, {0, y + 29}, {sheet.cols - 1, y + 29}, cv::Scalar(120));
    }
    for (double a : {-.69, .69}) {
        double worst = 0;
        auto scan = e.beginScan(c, {[&](const Event &ev) {
            if (ev.kind != Event::Kind::Submitted) return;
            const H m(ev.rawToCanvas.data());
            auto point = [&](double t) {
                const auto q = m * cv::Vec3d(320 + t * sin(a), 180 + t * cos(a), 1);
                return cv::Point2d(q[0] / q[2], q[1] / q[2]);
            };
            const auto d = point(20) - point(0);
            worst = std::max(worst, std::abs(atan2(d.y, d.x)));
        }});
        require(scan.code == Code::Ok, "diagonal begin");
        for (int i = 0; i < 32; ++i) {
            H h = H(cos(a), -sin(a), 160 + 28 * i, sin(a), cos(a), 1050 + 28 * i * tan(a), 0, 0, 1) *
                  H(.5, 0, -90, 0, .5, -160, 0, 0, 1);
            cv::Mat upright, raw;
            cv::warpPerspective(sheet, upright, h, {360, 640}, cv::INTER_LINEAR | cv::WARP_INVERSE_MAP);
            cv::rotate(upright, raw, cv::ROTATE_90_CLOCKWISE);
            require(e.pushFrame(scan.scan, raw.data, raw.cols, raw.rows, raw.step, i + 1, i * 10000LL).accepted,
                    "diagonal input");
        }
        e.endScan(scan.scan);
        auto r = e.wait(scan.scan);
        require(r->counts().committed == 32 && worst < .035, "diagonal paper axis");
        e.releaseResult(r);
    }
}

// Two-step evidence from vertical bars is meaningful only across the bars.
// A wrong pitch, flat paper or a repeated pattern must not certify a join.
static void ruleSpanChecks() {
    auto budget = std::make_shared<Budget>(Limits{});
    for (bool full : {true, false}) {
        const int h = full ? 60 : 144;
        for (int mode = 0; mode < 4; ++mode) {
            cv::Mat sheet(h, 120, CV_8U, cv::Scalar(213));
            if (mode < 2) {
                for (int x : {34, 48, 69})
                    sheet.colRange(x, x + 3).setTo(42);
            } else if (mode == 2) {
                for (int x = 0; x < 116; x += 10)
                    sheet.colRange(x, x + 3).setTo(42);
            }
            std::vector<FramePtr> frames;
            for (int i = 0; i < 3; ++i) {
                auto f = std::make_shared<Frame>();
                f->budget = budget;
                ++budget->frameCount;
                f->wholePaper = full;
                f->index = i;
                f->model.allocate(80 * h, budget, budget->frames);
                sheet(cv::Rect(10 * i, 0, 80, h)).copyTo(f->thumbnail());
                if (i) {
                    auto l = std::make_shared<PaperLinks>(budget);
                    l->adjacent.translation = true;
                    l->ruleTravel = mode == 1 ? 13 : 10;
                    l->adjacent.local = cv::Matx33d(1, 0, l->ruleTravel, 0, 1, 0, 0, 0, 1);
                    l->contactSpanPending = i == 2;
                    f->links = l;
                }
                frames.push_back(f);
            }
            ImageMotion::SpanChecks checks;
            std::vector<Pose> poses;
            require(ImageMotion::propose(frames, poses, nullptr, &checks) == (mode == 0),
                    "ambiguous or missing rule span");
            require(checks.evidence[2] == (mode == 0 ? 1 : -1), "missing span cache");
        }
    }
}

// Diagonal hand motion is not the angle of the type. Follow a printed
// horizontal line through three windows without a table rule to guide it.
static void diagonalText(bool full) {
    Engine engine(Engine::ImageOnly{});
    auto c = config(full ? 640 : 160, full ? 480 : 192);
    c.motionAwareSelection = c.hybridMotion = c.metricPaperMotion = true;
    c.wholePaper = c.normalizeDimPaper = full;
    c.uprightPaper = !full;
    c.diagnosticAcceptAll = false;
    cv::Mat sheet(1200, 2460, CV_8U, cv::Scalar(224));
    cv::RNG rng(815);
    for (int y = 24; y < sheet.rows; y += 32)
        for (int x = 0; x < sheet.cols - 144; x += 136)
            cv::putText(sheet, std::to_string(rng.uniform(10000, 99999)), {x + 8, y}, 0, .83,
                        cv::Scalar(28), 2, cv::LINE_AA);
    double worst = 0;
    auto scan = engine.beginScan(c, {[&](const Event &ev) {
        if (ev.kind != Event::Kind::Submitted) return;
        const cv::Matx33d m(ev.rawToCanvas.data());
        auto point = [&](int x) {
            const auto q = m * cv::Vec3d(x, c.height * .5, 1);
            return cv::Point2d(q[0] / q[2], q[1] / q[2]);
        };
        const auto d = point(c.width / 2 + 20) - point(c.width / 2);
        worst = std::max(worst, std::abs(atan2(d.y, d.x)));
    }});
    for (int i = 0; i < 80; ++i) {
        double z = 180. / c.width;
        const cv::Matx33d map(z, 0, 90 + 26 * i, 0, z, 300 + 26 * i * .21 - c.height * z / 2, 0, 0, 1);
        cv::Mat raw;
        cv::warpPerspective(sheet, raw, map, {c.width, c.height}, cv::INTER_LINEAR | cv::WARP_INVERSE_MAP);
        require(engine.pushFrame(scan.scan, raw.data, c.width, c.height, raw.step, i, 10000LL * (i + 1)).accepted,
                "diagonal text input");
    }
    engine.endScan(scan.scan);
    auto result = engine.wait(scan.scan);
    require(result->counts().committed == 80 && worst < .035, "tilted printed text");
    engine.releaseResult(scan.scan);
}

// Repeated columns can share a digit without sharing the rest of a row.
// Compare a genuine change in speed with a jump close to three column pitches.
static void repeatedColumns(bool full) {
    auto c = config(full ? 640 : 160, full ? 480 : 192);
    c.motionAwareSelection = c.hybridMotion = c.metricPaperMotion = true;
    c.wholePaper = c.normalizeDimPaper = full;
    c.uprightPaper = !full;
    c.diagnosticAcceptAll = false;
    cv::Mat page(650, 5200, CV_8U, cv::Scalar(224));
    cv::RNG rng(815);
    for (int y = 24; y < page.rows; y += 32)
        for (int x = 0; x < page.cols - 144; x += 136)
            cv::putText(page, std::to_string(rng.uniform(10000, 99999)), {x + 8, y}, 0, .83,
                        cv::Scalar(28), 2, cv::LINE_AA);
    Engine engine(Engine::ImageOnly{});
    for (bool jump : {false, true}) {
        auto scan = engine.beginScan(c);
        require(scan.code == Code::Ok, "column scan start");
        const double z = 180. / c.width;
        for (int i = 0; i < 80; ++i) {
            double a = .11 + .071 * sin(i * .047);
            int advance = 180 + 26 * i + (i >= 7 ? (jump ? 400 : -8) : 0) + (i >= 19 ? (jump ? 600 : -8) : 0);
            using H = cv::Matx33d;
            H map = H(cos(a), -sin(a), advance, sin(a), cos(a), 320 + 14 * sin(i * .067), 0, 0, 1) *
                    H(z, 0, -90, 0, z, -c.height * .5 * z, 0, 0, 1);
            cv::Mat raw;
            cv::warpPerspective(page, raw, map, {c.width, c.height}, cv::INTER_LINEAR | cv::WARP_INVERSE_MAP);
            require(engine.pushFrame(scan.scan, raw.data, c.width, c.height, raw.step, i, 100000 + 10000LL * i).accepted,
                    "column capture stopped");
        }
        engine.endScan(scan.scan);
        auto result = engine.wait(scan.scan);
        const auto counts = result->counts();
        require(counts.committed == 80 && !counts.unlocated && !counts.estimatedGaps &&
                    counts.segmentBreaks == (jump ? 2u : 0u) &&
                    result->status() == (jump ? Status::Segmented : Status::Complete),
                "wrong column joined or valid deceleration rejected");
        engine.releaseResult(scan.scan);
    }
}

// Two real gaps followed by a continuous, foreshortened table. The
// two-frame witnesses must protect the columns after the second gap.
static void perspectiveColumns() {
    using H = cv::Matx33d;
    auto c = config(496, 360);
    c.motionAwareSelection = c.hybridMotion = c.metricPaperMotion = true;
    c.diagnosticAcceptAll = false;
    auto k = std::make_shared<Calibration>(*c.calibration);
    k->rotation = c.rotation = Rotation::CounterClockwise90;
    c.calibration = k;
    cv::Mat sheet(2100, 2400, CV_8U, cv::Scalar(221));
    cv::RNG rng(6558);
    for (int y = 15; y < sheet.rows; y += 50) {
        for (int x = 0; x < sheet.cols - 154; x += 118) {
            cv::putText(sheet, std::to_string(rng.uniform(100, 9999)), {x + 5, y + 6}, 0, .76,
                        cv::Scalar(28), 2, cv::LINE_AA);
            cv::line(sheet, {x, y - 21}, {x, y + 29}, cv::Scalar(80), 1, cv::LINE_AA);
        }
        cv::line(sheet, {0, y + 29}, {sheet.cols - 1, y + 29}, cv::Scalar(120), 1, cv::LINE_AA);
    }
    Engine engine(Engine::ImageOnly{});
    std::vector<int> seams;
    double last = 0;
    auto scan = engine.beginScan(c, {[&](const Event &ev) {
        if (ev.kind != Event::Kind::Submitted) return;
        const auto p = H(ev.rawToCanvas.data()) * cv::Vec3d(c.width * .5, c.height * .5, 1);
        const double x = p[0] / p[2];
        if (x - last > c.height) seams.push_back(int(ev.sequence));
        last = x;
    }});
    require(scan.code == Code::Ok, "perspective start");
    for (int i = 0; i < 93; ++i) {
        const double a = .075 * sin(i * .06);
        const H map = H(cos(a), -sin(a), 160 + 28 * i, sin(a), cos(a), 1050, 0, 0, 1) *
                      H(1, 0, 0, 0, 1, 0, -.0015, 0, 1) * H(.5, 0, -90, 0, .5, -124, 0, 0, 1);
        cv::Mat upright, raw;
        cv::warpPerspective(sheet, upright, map, {360, 496}, cv::INTER_LINEAR | cv::WARP_INVERSE_MAP);
        if ((i >= 6 && i < 11) || (i >= 43 && i < 48)) upright.setTo(210);
        cv::rotate(upright, raw, cv::ROTATE_90_CLOCKWISE);
        require(engine.pushFrame(scan.scan, raw.data, c.width, c.height, raw.step, i + 1, 10000LL * (i + 1)).accepted,
                "perspective capture stopped");
    }
    engine.endScan(scan.scan);
    auto result = engine.wait(scan.scan);
    require(result->counts().segmentBreaks == 2 && seams == std::vector<int>({12, 49}),
            "missed a blank interval or split a continuous number column");
    engine.releaseResult(scan.scan);
}

static void textureScoreChecks() {
    cv::RNG rng(314);
    // Non-contiguous matrices, reverse searches and the final SIMD lanes.
    for (int width : {20, 25, 27, 28, 33, 58, 80}) {
        cv::Mat data(70, 92, CV_32F);
        rng.fill(data, cv::RNG::UNIFORM, -4., 4.);
        auto field = data(cv::Rect(5, 2, width, 60));
        auto tile = field(cv::Rect(width - 20, 34, 20, 26));
        cv::Mat scores, reference;
        cv::matchTemplate(field, tile, reference, cv::TM_CCOEFF_NORMED);
        textureScores(field, tile, scores);
        require(cv::norm(reference, scores, cv::NORM_INF) < 2e-5, "texture correlation changed");
        cv::Point peak;
        cv::minMaxLoc(scores, nullptr, nullptr, nullptr, &peak);
        require(peak == cv::Point(width - 20, 34), "lost edge peak");
        const cv::Mat patch = tile.clone();
        field.setTo(2);
        textureScores(field, patch, scores);
        require(cv::countNonZero(scores) == 0, "flat search gave a texture match");
        textureScores(field, tile, scores);
        require(cv::countNonZero(scores != 1) == 0, "flat patch produced an isolated peak");
    }
}

// A camera at a slight angle has a residual both along and across
// the advancing strip. Exercise letters, digits and straight rules
// in both the full-field and the rotated sensor coordinate systems.
static void printedSeams(bool turned) {
    const int h = turned ? 752 : 480, w = turned ? 440 : 640, step = 56;
    cv::Mat page(h, w + step * 7, CV_8U, cv::Scalar(207));
    for (int y = 36; y < h - 8; y += 52) {
        for (int x = 0; x < page.cols; x += 189)
            cv::putText(page, "TOT1001", {x, y}, 0, 1.05, cv::Scalar(30), 3, cv::LINE_AA);
        cv::line(page, {0, y + 12}, {page.cols - 1, y + 12}, cv::Scalar(104), 2);
    }
    MemoryCanvas canvas(std::make_shared<Budget>(Limits{}));
    penchat_scan::DarkPaperTone tone;
    for (int i = 0; i < 8; ++i) {
        cv::Mat raw(h, w, CV_8U);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x) {
                const double t = std::max(0., (x - w + 130.) / 130.);
                const int dy = int(std::round(t*t*13*(1.-2.*y/h))), dx = int(std::round(t*t*6));
                raw.at<uint8_t>(y,x) = page.at<uint8_t>(y + dy, std::min(x + dx + i*step, page.cols-1));
            }
        if (turned)
            cv::rotate(raw, raw, cv::ROTATE_90_CLOCKWISE);
        auto pose = rawToWork(raw.cols, raw.rows, turned ? Rotation::CounterClockwise90 : Rotation::None, w, h);
        pose(0, 2) += i * step;
        require(canvas.draw(raw, pose, cv::Matx33d::eye(), !i, turned ? nullptr : &tone,
                            turned, false, turned, false, true), "printed seam paint");
    }
    auto b = canvas.bounds();
    require(b.width == page.cols && b.height == h, "printed seam extent");
    int jumps = 0, ink = 0;
    std::vector<uint8_t> row(b.width), mask(b.width);
    for (int y = 2; y < h - 2; ++y) {
        require(canvas.row(y, row.data(), mask.data(), row.size()) == Code::Ok, "printed seam row");
        for (int x = w; x < b.width; x += step) {
            require(mask[x] && mask[x-1], "missing seam");
            jumps += std::abs(int(row[x]) - row[x-1]) > 85;
            ink += row[x] < 120;
        }
    }
    require(ink > h && jumps < h * .65, "torn or erased text at seam");
}

static void iconOverlap() {
    cv::Mat page(120, 260, CV_8U, cv::Scalar(190));
    cv::RNG rng(28);
    for (int i = 0; i < 130; ++i) {
        const cv::Point p(rng.uniform(5, 255), rng.uniform(4, 116));
        cv::circle(page, p, 3, cv::Scalar(158), -1);
    }
    cv::circle(page, {55, 60}, 39, cv::Scalar(60), 2);
    cv::rectangle(page, cv::Rect(36, 34, 36, 52), cv::Scalar(42), -1);
    cv::putText(page, "Assembly", {126,56}, 0, .7, cv::Scalar(70), 2);
    cv::GaussianBlur(page, page, {3, 3}, 0);
    const cv::Matx33d prior(1, 0, 14, 0, 1, 0, 0, 0, 1);
    auto crop = [&](int x) { return page(cv::Rect(x, 0, 160, 120)); };
    PaperLink local, span;
    require(ImageMotion::recoverField(crop(28), crop(14), crop(0), prior, {14, 0}, local, span) &&
            std::abs(local.local(0, 2)-14) < .2 && span.count >= 8, "icon overlap missing");
    require(!ImageMotion::recoverField(crop(28), crop(14), crop(80), prior, {14, 0}, local, span),
            "unrelated two-frame evidence");
    require(!ImageMotion::recoverField(crop(28), crop(14), crop(0), prior, {-3, 0}, local, span),
            "negative motion hint");
}

// A diagram edge supplies a plausible but biased translation. A later
// two-frame observation can seed a search, but cannot replace real ink.
static void settlingIcon() {
    using H = cv::Matx33d;
    auto budget = std::make_shared<Budget>(Limits{});
    cv::Mat strip(192, 240, CV_8U, cv::Scalar(205));
    cv::circle(strip, {93, 89}, 54, cv::Scalar(43), 3);
    cv::rectangle(strip, cv::Rect(65, 55, 58, 76), cv::Scalar(68), -1);
    for (int i = 0; i < 3; ++i)
        cv::line(strip, {73, 70 + 20*i}, {112 - i*5, 70 + 20*i}, cv::Scalar(240), 5);
    cv::RNG rng(112);
    for (int i = 0; i < 170; ++i) {
        const cv::Point p(rng.uniform(6,231), rng.uniform(6,185));
        cv::circle(strip, p, 2, cv::Scalar(140), -1);
    }
    Frame f[3];
    for (unsigned i = 0; i < 3; ++i) {
        auto &v = f[i];
        v.budget = budget;
        ++budget->frameCount;
        v.index = i;
        v.timestamp = 10000 * (i == 2 ? 3 : i);
        v.width = 160;
        v.height = 192;
        v.storage.allocate(160*192, budget, budget->frames);
        v.model.allocate(80*144, budget, budget->frames);
        strip(cv::Rect(16*i, 0, 160, 192)).copyTo(v.raw());
        auto small = v.thumbnail();
        resizeCamera(v.raw(), small, 80, 144);
    }
    auto a = std::make_shared<PaperLinks>(budget), b = std::make_shared<PaperLinks>(budget);
    a->adjacent.translation = true;
    a->adjacent.local = H(1,0,6, 0,1,0, 0,0,1);
    b->adjacent.local = H(1,0,8, 0,1,0, 0,0,1);
    b->skip.local = H(1,0,16, 0,1,0, 0,0,1);
    for (int i = 0; i < 8; ++i) {
        const cv::Point2f p(12 + (i%4)*12, 45 + (i/4)*40);
        b->adjacent.matches[i] = {p, p + cv::Point2f(8,0)};
        b->skip.matches[i] = {p, p + cv::Point2f(16,0)};
    }
    b->adjacent.count = 8;
    b->skip.count = 6;
    f[1].links = a;
    f[2].links = b;
    require(ImageMotion::recheckStart(f[0], f[1], f[2]), "repeated leading icon");
    const auto centre = f[1].links->adjacent.local * cv::Vec3d(40,72,1);
    require(std::abs(centre[0] - 48) < .05 && std::abs(centre[1] - 72) < .05,
            "icon centre misregistered");
    a->ambiguous = true;
    f[1].links = a;
    require(ImageMotion::recheckStart(f[0], f[1], f[2]) &&
            f[1].links->wideRecovered && f[2].links->skip.count >= 8,
            "lost icon with independent overlap");
    f[1].links = a;
    f[2].links = b;
    f[0].raw().setTo(215);
    f[0].thumbnail().setTo(215);
    require(!ImageMotion::recheckStart(f[0], f[1], f[2]) && f[1].links == a, "unsupported start join");
}

// A straight rule near the edge must appear once even if the pen lifts
// diagonally. Two separate parallel strokes must remain distinct.
static void uprightRulesAtSeam(bool turned) {
    const int h = turned ? 752 : 480, w = turned ? 440 : 640, step = 56;
    for (int skew : {0, 5, 7}) {
        MemoryCanvas canvas(std::make_shared<Budget>(Limits{}));
        penchat_scan::DarkPaperTone tone;
        for (int i = 0; i < 2; ++i) {
            cv::Mat raw(h, w, CV_8U, cv::Scalar(i ? 188 : 204));
            const int x = w - 4 + (i ? skew - step : 0);
            raw.colRange(x-1, x+2).setTo(18);
            if (!skew && i)
                raw.colRange(x+6, x+9).setTo(18);
            if (turned)
                cv::rotate(raw, raw, cv::ROTATE_90_CLOCKWISE);
            auto pose = rawToWork(raw.cols, raw.rows, turned ? Rotation::CounterClockwise90 : Rotation::None, w, h);
            pose(0, 2) += i * step;
            pose(1, 2) -= 14 * i;
            require(canvas.draw(raw, pose, cv::Matx33d::eye(), !i, turned ? nullptr : &tone,
                                turned, false, turned, false, true), "rule paint");
        }
        const auto b = canvas.bounds();
        std::vector<uint8_t> row(b.width), mask(b.width);
        for (int y = 0; y < h; ++y) {
            require(canvas.row(y, row.data(), mask.data(), row.size()) == Code::Ok, "rule row");
            int ink = 0;
            for (int x = w - 15; x < w + 15; ++x)
                ink += row[x] < 100;
            require(ink == (skew ? 3 : 6) && row[w-4] < 100, "forked or erased vertical rule");
        }
    }
}

// The first rule at a column entrance is visible before actual corners
// reach the centre. A directly measured two-step span can anchor the
// new piece, provided both displacements agree.
static void ruledRestart() {
    auto budget = std::make_shared<Budget>(Limits{});
    PaperLinks a(budget), b(budget);
    a.ruleTravel = b.ruleTravel = 4;
    a.adjacent.translation = b.adjacent.translation = true;
    a.adjacent.local = b.adjacent.local = cv::Matx33d(1,0,4,0,1,0,0,0,1);
    b.skip.count = 11;
    for (unsigned i = 0; i < b.skip.count; ++i) {
        const cv::Point2f p(8 + i % 4 * 12, 8 + i / 4 * 18);
        b.skip.matches[i] = {p, p + cv::Point2f(8,0)};
    }
    require(ImageMotion::anchoredSpan(a,b), "rule recovery ignored independent landmarks");
    a.estimated = true;
    require(!ImageMotion::anchoredSpan(a,b), "estimated rule cannot restart");
    a.estimated = false;
    b.adjacent.local(0,2) += 3;
    require(!ImageMotion::anchoredSpan(a,b), "contradictory span accepted");
    b.adjacent.local(0,2) -= 3;
    b.skip.count = 5;
    require(!ImageMotion::anchoredSpan(a,b), "sparse restart");
}

static void midStrokeConflict() {
    using H = cv::Matx33d;
    for (bool full : {false, true}) {
        const int w = full ? 640 : 160, h = full ? 480 : 192;
        const int delta = w/8;
        cv::Mat paper(h, w + 2*delta, CV_8U);
        cv::RNG rng(807);
        rng.fill(paper, cv::RNG::UNIFORM, 16, 234);
        auto budget = std::make_shared<Budget>(Limits{});
        std::vector<FramePtr> frames;
        for (int i=0; i<3; ++i) {
            auto f = std::make_shared<Frame>();
            f->budget=budget;
            ++budget->frameCount;
            f->width=w; f->height=h; f->wholePaper=full;
            f->index=30+i; f->timestamp=100000+10000*i;
            f->storage.allocate(w*h,budget,budget->frames);
            f->model.allocate(80*f->thumbnailHeight(),budget,budget->frames);
            paper(cv::Rect(i*delta,0,w,h)).copyTo(f->raw());
            auto small=f->thumbnail();
            cv::resize(f->raw(),small,small.size(),0,0,cv::INTER_AREA);
            auto links=std::make_shared<PaperLinks>(budget);
            links->adjacent.translation=true;
            links->adjacent.local=H(1,0,i==1?8:10,0,1,0,0,0,1);
            if(i==2) {
                links->skip.local=H(1,0,20,0,1,0,0,0,1);
                links->skip.count=12;
                for (int k=0;k<12;++k) {
                    cv::Point2f p(10+k%4*12,9+k/4*17);
                    links->skip.matches[k]={p,p+cv::Point2f(20,0)};
                }
            }
            f->links=links;
            frames.push_back(f);
        }
        std::vector<Pose> out;
        require(ImageMotion::propose(frames,out) && out.size()==3,"lost verified mid-stroke column");
        const auto centre = out.back().work * cv::Vec3d(80, frames.back()->thumbnailHeight(), 1);
        require(std::abs(centre[0] - 120) < .7, "stale rule step after recovery");
        frames[1]->raw().setTo(248);
        frames[1]->thumbnail().setTo(248);
        require(!ImageMotion::propose(frames,out),"unsupported middle exposure joined");
    }
}

static void washedFieldEdge() {
    const auto unit = cv::Matx33d::eye();
    MemoryCanvas canvas(std::make_shared<Budget>(Limits{}));
    penchat_scan::DarkPaperTone tone;
    cv::Mat first(480,640,CV_8U,cv::Scalar(202));
    first.colRange(525,530).setTo(20);
    first.rowRange(220,230).colRange(598,602).setTo(10);
    auto next=first.clone();
    next.setTo(202);
    next.colRange(502,506).setTo(20);
    auto pose=unit;
    pose(0,2)=96;
    require(canvas.draw(first,unit,unit,true,&tone,false,false,false,false,true),"washed field");
    std::vector<uint8_t> g(736), m(736);
    require(canvas.row(140,g.data(),m.data(),g.size())==Code::Ok && m[599] && g[599]>145,
            "edge invisible before next exposure");
    require(canvas.draw(next,pose,unit,false,&tone,false,false,false,false,true),"second exposure");
    require(canvas.row(140,g.data(),m.data(),g.size())==Code::Ok && g[599]<70 && m[735],
            "washed stroke not recovered or tail cropped");
    require(canvas.row(224,g.data(),m.data(),g.size())==Code::Ok && g[599]<70 && g[527]<70,
            "clear ink overwritten");
}

static void palePrint() {
    // The optical transfer must separate gray ink from white paper without
    // changing the same values on other profiles.
    const auto unit = cv::Matx33d::eye();
    for (bool enhance : {false, true}) {
        MemoryCanvas canvas(std::make_shared<Budget>(Limits{}));
        cv::Mat raw(128, 256, CV_8U);
        for (int x = 0; x < 256; ++x)
            raw.col(x).setTo(x);
        require(canvas.draw(raw, unit, unit, true, nullptr, false, false, false, false,
                            false, enhance), "pale print");
        std::vector<uint8_t> row(256), mask(256);
        require(canvas.row(60, row.data(), mask.data(), row.size()) == Code::Ok, "pale print row");
        require(std::is_sorted(row.begin(), row.end()) && row.front() == 0 && row.back() == 255,
                "clipped print detail");
        require(enhance ? row[240] - row[160] >= 150 : row[160] == 160 && row[240] == 240,
                "ink contrast or profile isolation");
    }
}

static void tiltedContactPrint() {
    using H = cv::Matx33d;
    Engine engine(Engine::ImageOnly{});
    auto c = config(160, 192);
    c.uprightPaper = c.hybridMotion = c.motionAwareSelection = c.metricPaperMotion = true;
    c.liftDarkPaper = true;
    cv::Mat paper(420, 1400, CV_8U);
    cv::RNG rng(918);
    rng.fill(paper, cv::RNG::NORMAL, 210, 9);
    cv::putText(paper, "Assembly language", {42,228}, 0, 1.3, cv::Scalar(18), 3);
    cv::rectangle(paper, {780,178,540,83}, cv::Scalar(54), -1);
    cv::putText(paper, "INSTRUCTION TABLE", {798,231}, 0, 1.25, cv::Scalar(240), 3);
    auto scan = engine.beginScan(c, {});
    for (int i = 0; i < 26; ++i) {
        cv::Mat f;
        const H projection = H(1,0,160+i*39,0,1,207,0,0,1) *
                             H(1,0,0,0,1,0,.002,0,1) * H(1,0,-80,0,1,-96,0,0,1);
        cv::warpPerspective(paper, f, projection, {160,192}, cv::INTER_LINEAR|cv::WARP_INVERSE_MAP);
        require(engine.pushFrame(scan.scan, f.data, 160, 192, f.step, i+1, i*10200LL).accepted, "tilted push");
    }
    engine.endScan(scan.scan);
    auto r = engine.wait(scan.scan);
    const auto d = r->counts();
    std::cout << "tilted contact " << d.committed << "/" << d.selected << " breaks " << d.segmentBreaks
              << " " << r->reason() << " width " << r->bounds().width << std::endl;
    require(d.committed == 26 && !d.unlocated && !d.segmentBreaks && !d.estimatedGaps &&
            r->bounds().width > 1050 && r->bounds().width < 1250, "lost tilted paper");
    engine.releaseResult(r);
}

// The same forward displacement occupies almost half of the observation
// width. Exercise two windows, repeated rows, and the three field layouts.
static void fastPrintedRows() {
    for (int mode : {0, 1, 2}) {
        const bool turned = mode == 1, full = mode == 2;
        const int w = full ? 640 : turned ? 360 : 160;
        const int h = full ? 480 : turned ? 496 : 192;
        auto c = config(turned ? h : w, turned ? w : h);
        c.diagnosticAcceptAll = false;
        c.uprightPaper = !full;
        c.liftDarkPaper = !turned && !full;
        c.wholePaper = c.normalizeDimPaper = full;
        c.motionAwareSelection = c.metricPaperMotion = c.hybridMotion = true;
        if (turned) {
            auto k = std::make_shared<Calibration>(*c.calibration);
            c.rotation = k->rotation = Rotation::CounterClockwise90;
            c.calibration = k;
        }
        cv::Mat book(h*2, w*24, CV_8U);
        cv::RNG rng(918);
        rng.fill(book, cv::RNG::NORMAL, 210, 16);
        for (int y = h/2+36; y < book.rows-h/2; y += 64)
            for (int x = 60; x < book.cols; x += 400)
                cv::putText(book, "INSTRUCTION 11001001", {x,y}, 0, 1., cv::Scalar(31), 2, cv::LINE_AA);
        Engine engine(Engine::ImageOnly{});
        auto scan = engine.beginScan(c, {});
        constexpr int count = 43;
        const int advance = w * 36 / 80;
        using H = cv::Matx33d;
        for (int i = 0; i < count; ++i) {
            cv::Mat raw;
            const auto pose = H(1,0,w+i*advance,0,1,h,0,0,1) *
                              H(1,0,0,0,1,0,mode == 0 ? .001 : 0.,0,1) *
                              H(1,0,-w/2.,0,1,-h/2.,0,0,1);
            cv::warpPerspective(book, raw, pose, {w,h}, cv::INTER_LINEAR | cv::WARP_INVERSE_MAP);
            if (turned)
                cv::rotate(raw, raw, cv::ROTATE_90_CLOCKWISE);
            require(engine.pushFrame(scan.scan, raw.data, raw.cols, raw.rows, raw.step, i+1, i*10500LL).accepted,
                    "fast printed ingress");
        }
        engine.endScan(scan.scan);
        auto result = engine.wait(scan.scan);
        const auto d = result->counts();
        require(result->status() == Status::Complete && d.committed == count &&
                !d.unlocated && !d.segmentBreaks && !d.estimatedGaps, "fast printed gap");
        require(std::abs(result->bounds().width - w - (count-1)*advance) < 20, "fast printed drift");
        engine.releaseResult(result);
    }
}

// An oblique sweep exposes a thin strip along the top or bottom of the
// previous frame. The digits must continue across that horizontal seam.
static void lateralInk() {
    for (int mode : {0, 1, 2}) for (int sign : {-1, 1}) {
        const bool full = mode == 2, turned = mode == 1;
        const int w = full ? 640 : turned ? 360 : 160;
        const int h = full ? 480 : turned ? 496 : 192;
        const int step = w/6, extra = h/16;
        cv::Mat page(h + 2*extra, w + step + 64, CV_8U, cv::Scalar(207));
        for (int y : {extra, h+extra})
            for (int x = 6; x < page.cols; x += 130)
                cv::putText(page, "1010", {x,y+9}, 0, mode == 0 ? .63 : 1.08, cv::Scalar(24), 2, cv::LINE_AA);
        MemoryCanvas canvas(std::make_shared<Budget>(Limits{}));
        penchat_scan::DarkPaperTone tone;
        for (int i = 0; i < 2; ++i) {
            cv::Mat raw = page(cv::Rect(12+i*(step+5),extra+sign*i*extra,w,h)).clone();
            if (turned)
                cv::rotate(raw, raw, cv::ROTATE_90_CLOCKWISE);
            auto pose = rawToWork(raw.cols, raw.rows, turned ? Rotation::CounterClockwise90 : Rotation::None,w,h);
            pose(0,2) += step*i;
            pose(1,2) += sign*i*extra;
            require(canvas.draw(raw,pose,cv::Matx33d::eye(),!i,full ? &tone : nullptr,
                                turned,false,false,mode == 0,true), "side seam draw");
        }
        const auto b = canvas.bounds();
        std::vector<uint8_t> pixels(b.width), mask(b.width);
        unsigned errors = 0, ink = 0;
        for (int row = 0; row < 10; ++row) {
            const int y = sign > 0 ? h + row : extra - 1 - row;
            require(canvas.row(y,pixels.data(),mask.data(),b.width) == Code::Ok, "side seam row");
            for (int x = step+10; x < w-10; ++x) {
                const int expected = page.at<uint8_t>(sign > 0 ? y+extra : y,x+12);
                ink += expected < 100;
                errors += !mask[x] || std::abs(pixels[x] - expected) > 70;
            }
        }
        require(ink > 60 && errors < unsigned(w), "side seam torn or blank");
    }
}

static void cpuScans() {
    fastPrintedRows();
    lateralInk();
    palePrint();
    tiltedContactPrint();
    ruledRestart();
    midStrokeConflict();
    washedFieldEdge();
    settlingIcon();
    uprightRulesAtSeam(true);
    uprightRulesAtSeam(false);
    printedSeams(true);
    printedSeams(false);
    iconOverlap();
    perspectiveColumns();
    repeatedColumns(true);
    repeatedColumns(false);
    textureScoreChecks();
    ruleSpanChecks();
    diagonalText(true);
    diagonalText(false);
    leadingPaperRule();
    diagonalPrint();
    provisionalPaperEnd();
    transverseSeam();
    fullFieldShortGap();
    obliqueLight();
    narrowCornerSpan();
    contactSparseWindow(false);
    contactSparseWindow(true);
    rotatedPerspective(640, 360, -.0015);
    rotatedPerspective(752, 440, .0015);
    contactTransitions();
    shadedContactGap();
    nonPaperTail();
    digitShoulder();
    contactDensity();
    paperFibreFit();
    seamAudit();
    repeatedExposure();
    contactCorner();
    contactTable();
    nativeContactStart();
    nativeContactLong();
    gatedStart();
    uprightFold(39, 1., 1.055, 0., 0.);
    uprightFold(39, 1.11, 1.11, 0., 0.);
    uprightFold(24, 1.055, 1.055, .035, 27.);
    uprightFold(32, 1., 1., .13, 0.);
    uprightFold(48, 1., 1.055, 0., 0.);
    paperOutline();
    dimUprightPaper();
    calibratedOverlap();
    linearEdgeLight();
    uprightLongText({640, 480}, 2);
    uprightLongText({752, 440}, 3);
    paperExposureOverlap();
    uprightColumns({496, 360}, 70, .105);
    uprightColumns({640, 480}, 23, -.105);
    uprightColumns({640, 360}, 70, .105);
    uprightColumns({752, 440}, 23, -.105);
    cpuScan(640, 480, true, 47);
    for (auto size : {cv::Size(496, 360), cv::Size(640, 480), cv::Size(640, 360), cv::Size(752, 440)})
        cpuScan(size.width, size.height, false, 57);
    cpuScan(640, 480, true, 9, 0);
    cpuScan(640, 480, true, 9, 6);
    cpuScan(640, 480, false, 43, 36);
    cpuScan(640, 480, false, 39, 32);
    cpuScan(640, 480, true, 97, 4, 7, 55);
    cpuScan(640, 480, true, 72, 4, 7, 16); // Two breaks within one window.
    cpuScan(640, 480, false, 78, 31, 33);
    cpuScan(640, 480, false, 87, 32, 36, 68);
    cpuScan(640, 480, true, 84, 0, 35);
}
int main(int argc,char **argv) {
    try {
        if (argc == 2 && std::string(argv[1]) == "--paper-gaps") {
            const int steps[] = {16, 65, 23, 70, 42, 97};
            for (auto size :
                 {cv::Size(496, 360), cv::Size(640, 480), cv::Size(640, 360), cv::Size(752, 440)}) {
                for (int mode = 0; mode < 6; ++mode)
                    uprightColumns(size, steps[mode], mode % 2 ? .105 : -.105, mode);
                for (int mode : {0, 5})
                    uprightColumns(size, steps[mode], mode % 2 ? .105 : -.105, mode, true);
            }
            return 0;
        }
        if (argc == 2 && std::string(argv[1]) == "--image-only") {
            cpuScans();
            return 0;
        }
        if (argc >= 2 && std::string(argv[1]) == "--full-field") {
            fullFieldYaw(argc > 2 ? std::stod(argv[2]) : 7., argc > 3 ? std::stoul(argv[3]) : 240,
                         argc > 4 ? argv[4] : "");
            return 0;
        }
        if (argc==2 && std::string(argv[1])=="--hybrid") {
            hybridPipeline();
            return 0;
        }
        if(argc==2&&std::string(argv[1])=="--paper-prefetch") {
            paperPreparationOverlap();std::puts("PAPER_FEATURE_PREFETCH_ORDER_CANCEL_FAILURE_AND_RELEASE_OK");return 0;
        }
        if(argc==2&&std::string(argv[1])=="--metric-boundaries") {
            boundaries(true);std::puts("METRIC_WINDOW_COMMIT_AND_FLUSH_BOUNDARIES_OK");return 0;
        }
        if(argc==2&&std::string(argv[1])=="--motion-selection") {
            motionEndpoints();std::puts("STREAM32_MOTION_FIRST_LAST_ACCOUNTING_AND_RELEASE_OK");return 0;
        }
        dimWhitePaper();
        if(argc==2&&std::string(argv[1])=="--paper-normalization") {
            std::puts("STREAM32_DIM_PAPER_MODEL_RENDER_AND_ORIGINAL_RETENTION_OK");return 0;
        }
        motionEndpoints();
        preparation();
        std::fprintf(stderr, "TEST coordinates\n");
        coordinate();
        std::fprintf(stderr, "TEST boundaries\n");
        boundaries();
        std::fprintf(stderr, "TEST pressure\n");
        pressure();
        std::fprintf(stderr, "TEST sessions\n");
        sessionsAndFailure();
        residentModel();
        std::fprintf(stderr, "TEST canvas and ownership\n");
        canvasAndCopies();
        synchronousFacade();
        std::puts("STREAM32_CONTRACTS_OK");
        return 0;
    } catch (const std::exception &e) {
        std::fprintf(stderr, "FAIL: %s\n", e.what());
        return 1;
    }
}
