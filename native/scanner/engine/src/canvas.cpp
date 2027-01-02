#include "bounded.hpp"
#include "internal.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <opencv2/imgproc.hpp>
namespace pen::stream {
namespace {
constexpr std::size_t hotBytes = 128 * 128 * 5;
std::uint32_t word(const std::uint8_t *p) {
    std::uint32_t v;
    std::memcpy(&v, p, 4);
    return v;
}
// Cold tiles retain exact float/mask values. Row offsets avoid expanding all
// 128 rows for every single PNG/preview row; the index lives in budgeted pages.
void unpackRow(const std::uint8_t *src, std::size_t length, int row, std::uint8_t *dst) {
    std::size_t p = word(src + row * sizeof(std::uint32_t)), i = row * 128;
    const std::size_t end = row == 127 ? length : word(src + (row + 1) * sizeof(std::uint32_t));
    while (p < end) {
        unsigned n = unsigned(src[p]) | (unsigned(src[p + 1]) << 8);
        p += 2;
        for (unsigned k = 0; k < n; ++k, ++i) {
            std::memcpy(dst + i * 4, src + p, 4);
            dst[128 * 128 * 4 + i] = src[p + 4];
        }
        p += 5;
    }
}
void unpack(const std::uint8_t *src, std::size_t length, std::uint8_t *dst) {
    for(int row=0;row<128;++row)unpackRow(src,length,row,dst);
}
} // namespace
bool MemoryCanvas::compress(Tile &t) {
    std::lock_guard<std::recursive_mutex> guard(budget_->admission);
    if (!t.hot.size())
        return false;
    const auto *p = t.hot.bytes();
    std::size_t out = T * sizeof(std::uint32_t);
    for (unsigned i = 0; i < N;) {
        if(i % T == 0) {
            const auto offset=static_cast<std::uint32_t>(out);
            std::memcpy(scratch_.data()+(i/T)*sizeof(offset),&offset,sizeof(offset));
        }
        unsigned j = i + 1;
        auto v = word(p + i * 4);
        auto mask = p[N * 4 + i];
        while (j < N && j % T != 0 && word(p + j * 4) == v && p[N * 4 + j] == mask)
            ++j;
        scratch_[out++] = std::uint8_t(j - i);
        scratch_[out++] = std::uint8_t((j - i) >> 8);
        std::memcpy(scratch_.data() + out, p + i * 4, 4);
        out += 4;
        scratch_[out++] = mask;
        i = j;
    }
    const auto need = (out + 4095) & ~std::size_t(4095);
    if (need >= t.hot.size())
        return false;
    t.cold.allocate(out, budget_, budget_->canvas);
    std::memcpy(t.cold.bytes(), scratch_.data(), out);
    t.coldSize = out;
    t.hot.clear();
    return true;
}
bool MemoryCanvas::room(std::size_t n) {
    if (!*budget_->reason(n))
        return true;
    // Tile count is bounded by the canvas budget, no unbounded LRU history.
    std::vector<Tile *> candidates;
    candidates.reserve(tiles_.size());
    for (auto &e : tiles_)
        if (e.second->hot.size() && !e.second->pinned)
            candidates.push_back(e.second.get());
    std::sort(candidates.begin(), candidates.end(),
              [](auto *a, auto *b) { return a->age < b->age; });
    for (auto *t : candidates) {
        try { compress(*t); } catch (const std::bad_alloc &) { /* Preserve the hot tile. */ }
        if (!*budget_->reason(n))
            return true;
    }
    return false;
}
bool MemoryCanvas::heat(Tile &t) {
    std::lock_guard<std::recursive_mutex> guard(budget_->admission);
    if (t.hot.size()) {
        t.age = ++clock_;
        return true;
    }
    if (!room(hotBytes))
        return false;
    if (t.cold.size()) {
        unpack(t.cold.bytes(), t.coldSize, scratch_.data());
    } else {
        std::fill(scratch_.begin(), scratch_.begin() + hotBytes, 0);
    }
    t.hot.allocate(hotBytes, budget_, budget_->canvas);
    std::memcpy(t.hot.bytes(), scratch_.data(), hotBytes);
    t.cold.clear();
    t.age = ++clock_;
    return true;
}
namespace {
// The illuminated strip and the adjacent dark rail identify the fixed
// housing in the native SC031GS field. Inspect the uncorrected sensor data:
// normalised paper and black printing can have similar output levels.
struct PaperAperture {
    bool active = false;
    // Sensor coordinates in Cherry's native 1:1 acquisition, unrelated
    // to the display. Unrecognised optical fields pass through unchanged.
    static constexpr int railEnd = 44, clearStart = 316;
    std::array<short, 640> top, bottom;

    // During lift the upper right corner can close progressively. Look for
    // a sloping boundary of a connected, low-variance shadow. Never key out
    // isolated dark pixels or use darkness by itself to classify printed ink.
    static std::pair<float, float> shadow(const cv::Mat &gray) {
        constexpr int pitch = 6, columns = 48, rows = 34;
        int depth[columns]{}, extended[columns]{};
        bool glare = false;
        for (int i = 0; i < columns; i++) {
            int x = gray.cols - 10 - i * pitch;
            for (int j = 0; j < rows; j++) {
                int sum = 0, sq = 0;
                for (int y = j * pitch; y < (j + 1) * pitch; y += 2) {
                    const auto *p = gray.ptr<uint8_t>(y) + x;
                    for (int k = 0; k < pitch; k += 2) {
                        int v = p[k];
                        sum += v;
                        sq += v * v;
                    }
                }
                const int variance = 9 * sq - sum * sum;
                if (sum < 9 * 13 || sum > 9 * 36 || variance > 81 * 48)
                    break;
                extended[i] += pitch;
                if (depth[i] == j * pitch && sum <= 9 * 32 && variance <= 81 * 32)
                    depth[i] += pitch;
                else
                    glare = true;
            }
            if (i == 4 && *std::max_element(extended, extended + 5) < 18)
                return {};
        }
        // A bright stripe inside a deep, rising tip shadow can break the
        // connected run on the outer columns. Only extend an existing fit
        // with broad support. Preserve small dark printed corner details.
        auto fit = [&](const int *samples, bool bright) -> std::pair<float, float> {
            int support = 0;
            float slope = 0, height = 0;
            for (int i = 0; i < (bright ? 10 : 6); i++)
                for (int j = i + 5; j < columns; j++) {
                    if (samples[j] < pitch)
                        continue;
                    float k = float(samples[i] - samples[j]) / ((j - i) * pitch);
                    if (k < .32f || k > 1.15f)
                        continue;
                    float h = samples[i] + k * (7 + i * pitch);
                    int n = 0;
                    for (int m = 0; m < columns; m++)
                        if (samples[m] && std::abs(samples[m] + k * (7 + m * pitch) - h) <= pitch)
                            ++n;
                    if (n > support && n * 2 * pitch * k >= h) {
                        support = n;
                        slope = k;
                        height = h;
                    }
                }
            if (support < 6 || (bright && (support < 12 || height < 100)))
                return {};
            return {height + pitch, slope};
        };
        const auto standard = fit(depth, false);
        if (!glare)
            return standard;
        const auto wider = fit(extended, true);
        return wider.first > standard.first + 2 * pitch ? wider : standard;
    }
    void prepare(const cv::Mat &gray) {
        if (gray.cols != int(top.size()) || gray.rows != 480)
            return;
        int rail = 0;
        for (int y = 64; y < 416; y += 16) {
            const auto *p = gray.ptr<uint8_t>(y);
            rail += p[12] > 65 && p[12] - p[30] > 32 && p[30] < 45;
        }
        if (rail < 16)
            return;
        active = true;
        auto wedge = shadow(gray);
        for (int x = 0; x < gray.cols; x++) {
            // Calibrated arcs of the two left baffles and the rounded
            // leading edge. Keep the full height through the clear centre.
            const float left = std::max(0.f, (clearStart - x) / 274.f);
            const float right = std::max(0.f, (x - 360) / 280.f);
            const float lip = right * right;
            top[x] = std::ceil(std::max(54 * left + 21 * lip, wedge.first - wedge.second * (639 - x)));
            bottom[x] = 479 - std::ceil(84 * left + 21 * lip);
        }
    }
};

// A saturated wedge attached to the advancing corner can be an obstruction
// above the page. Keep the first observation visible, but allow a later
// unobstructed view of those pixels. A black glyph is not a clipped corner.
struct ContactCorner {
    static constexpr uint8_t provisional = 1;
    std::array<int, 192> width{};
    bool active = false;
    void detect(const cv::Mat &gray) {
        if (gray.cols != 160 || gray.rows != 192 || gray.ptr<uint8_t>(0)[159] > 12)
            return;
        int depth = 0;
        for (; depth < gray.rows; ++depth) {
            const auto *row = gray.ptr<uint8_t>(depth);
            int n = 0;
            while (n < gray.cols && row[gray.cols - n - 1] <= 12)
                ++n;
            if (n > gray.cols / 2)
                return;
            if (n < 2)
                break;
            width[depth] = n;
        }
        if (depth < 22 || depth > 144 || width[0] < 12)
            return;
        const double slope = double(width[0] - width[depth - 1]) / (depth - 1);
        if (slope < .18 || slope > .85)
            return;
        int straight = 0, contrast = 0;
        for (int y = 0; y < depth; ++y) {
            straight += std::abs(width[y] - (width[0] - slope * y)) <= 3;
            contrast += gray.ptr<uint8_t>(y)[gray.cols - width[y] - 5] >= 55;
        }
        active = straight * 5 >= depth * 4 && contrast * 4 >= depth * 3;
        // Include the penumbra beyond the last clipped row.
        if (active)
            for (int y = 0; y < depth + 12; ++y)
                width[y] = std::max(width[y], int(std::ceil(width[0] - slope * y))) + 7;
    }
    bool covers(double x, double y) const {
        const int row = int(y);
        return active && row >= 0 && row < int(width.size()) && width[row] &&
               x >= 160 - width[row];
    }
};

// The contact lamp falls off most strongly at the top and bottom. Learn
// the bright background at fixed sensor locations, never from the shape
// of a word on the stitched page. Dark printed blocks cannot set the gain.
struct ContactLight {
    static constexpr int across = 8, along = 16;
    float gains[along][across]{};
    bool active = false;
    void prepare(const cv::Mat &gray, PaperLightHistory &history) {
        if (gray.cols != 160 || gray.rows != 192)
            return;
        float paper[along][across];
        float level = 0;
        for (int j = 0; j < along; ++j)
            for (int i = 0; i < across; ++i) {
                // At most 60 observations in this cell. Only count the
                // occupied high bins to find the same exact percentile.
                std::array<uint8_t, 256> bin{};
                int count = 0, high = 0;
                const int centre = j < 11 ? 6 + 14 * j : 160 + 7 * (j - 11);
                const int radius = j < 11 ? 5 : 2;
                for (int y = centre - radius; y <= centre + radius; y += 2) {
                    auto *row = gray.ptr<uint8_t>(y);
                    for (int x = 20 * i; x < 20 * i + 20; x += 2) {
                        high = std::max(high, int(row[x]));
                        ++bin[row[x]];
                        ++count;
                    }
                }
                int rank = count * 17 / 100;
                while (high && rank >= bin[high])
                    rank -= bin[high--];
                paper[j][i] = high;
                if (j >= 4 && j < 12 && i >= 4)
                    level = std::max(level, paper[j][i]);
            }
        if (level < 130)
            return;
        if (!history.active)
            history.level = level;
        else
            history.level += .08f * (level - history.level);
        // A diagonal sweep exposes the lower rim on every frame. Admit
        // stronger compensation only for a broad, consistent falloff.
        int supported = 0;
        for (int i = 0; i < across; ++i)
            if (paper[11][i] > paper[13][i] && paper[13][i] > paper[15][i] &&
                paper[15][i] > .40f * level && paper[15][i] < .86f * level &&
                paper[11][i] - paper[13][i] < .22f * level && paper[13][i] - paper[15][i] < .27f * level)
                ++supported;
        const bool gradient = supported >= 5;
        for (int j = 0; j < along; ++j)
            for (int i = 0; i < across; ++i) {
                auto &stored = history.white[j][i];
                const float sample = paper[j][i] / level;
                if (!history.active)
                    stored = 1.f;
                // A transient shadow or ink entering a bin must not
                // brighten the corresponding strip in the next frame.
                const bool edge = j >= 11;
                if (sample > (edge ? .40f : .60f) && sample < 1.08f &&
                    (!edge || gradient || sample >= .85f || sample >= stored))
                    stored += (sample - stored) *
                              (!history.active ? 1.f : sample > stored ? .6f : edge ? .24f : .08f);
                gains[j][i] = bounded(history.level / (level * stored), .93f, edge ? 2.16f : 1.36f);
            }
        history.active = active = true;
    }
    float apply(float x, float y, float v) const {
        const float u = (x - 9.5f) / 20.f;
        const float t = y < 160.f ? (y - 6.f) / 14.f : 11.f + (y - 160.f) / 7.f;
        const int i = bounded(int(u), 0, across - 2), j = bounded(int(t), 0, along - 2);
        auto at = [&](int k) {
            return gains[k][i] + (u - i) * (gains[k][i + 1] - gains[k][i]);
        };
        const float k = at(j);
        return std::min(250.f, v * bounded(k + (t - j) * (at(j + 1) - k), .9f, 2.2f));
    }
};

// The advancing paper edge is at the last sensor rows after a quarter
// turn. Measure the residual falloff in bands across the pen, after the
// board-specific optical correction. This never feeds back into tracking.
struct UprightLight {
    static constexpr int bands = 12;
    std::array<float, bands> drop{}, gain{}, correction{}, slope{};
    float across = 0, along = 0;
    bool active = false;

    bool linear = false;
    void prepare(const cv::Mat &gray, PaperLightHistory &history, bool brighten, bool linearEdge) {
        linear = linearEdge;
        if (gray.rows < 96 || gray.cols < 96)
            return;
        using penchat_scan::PaperHistogram;
        PaperHistogram meter;
        float samples[bands][3];
        std::array<float, bands> slopes{};
        unsigned valid = 0;
        for (int band = 0; band < bands; ++band) {
            const int first = band * gray.cols / bands, last = (band + 1) * gray.cols / bands;
            for (int j = 0; j < 3; ++j) {
                PaperHistogram hist;
                const int y0 = gray.rows * (65 + 16 * j) / 100;
                for (int y = y0; y < y0 + gray.rows / 50; y += 2) {
                    const auto *row = gray.ptr<uint8_t>(y);
                    for (int x = first; x < last; x += 3) {
                        hist.add(row[x]);
                        if (band >= 2 && band < bands - 2)
                            meter.add(row[x]);
                    }
                }
                samples[band][j] = hist.percentile(82);
            }
            const auto &p = samples[band];
            // With side illumination the middle band's paper level falls
            // about halfway to the edge. Reject ink and isolated dark bands.
            const float fraction = linear ? .5f : .25f;
            if (p[2] >= 24 && p[0] <= 246 && p[2] > .6f * p[0] &&
                std::abs(p[0] - p[1] - fraction * (p[0] - p[2])) <= .075f * p[0])
                slopes[valid++] = 1 - p[2] / p[0];
        }
        float median = 0;
        if (valid >= bands / 2) {
            std::nth_element(slopes.begin(), slopes.begin() + valid / 2, slopes.begin() + valid);
            median = bounded(slopes[valid / 2], 0.f, linear ? .35f : .20f);
        }
        auto &falloff = history.falloff;
        if (!history.active)
            falloff = median;
        else if (valid >= bands / 2)
            falloff += .09f * (median - falloff);
        median = falloff;
        // Use a stable scan-local paper level. A patch of ink entering
        // the field must not switch the exposure between adjacent strips.
        const float white = meter.percentile(85);
        auto &level = history.level;
        if (!history.active)
            level = white;
        else if (white >= 32)
            level += (white - level) * (white > level ? .20f : .035f);
        const bool dim = brighten && level >= 32 && level < 208;
        for (int band = 0; band < bands; ++band) {
            auto &h = history.white[band];
            for (int j = 0; j < 3; ++j) {
                const float sample = samples[band][j];
                if (!history.active)
                    h[j] = sample;
                else
                    h[j] += (sample - h[j]) * (sample > h[j] ? .35f : .015f);
            }
            const float delta = 1 - h[2] / std::max(24.f, h[0]);
            const float local = bounded(delta, median - .065f, median + .065f);
            drop[band] = median < .025f ? 0 : bounded(local, 0.f, linear ? .36f : .22f);
            gain[band] = dim ? bounded(208.f / std::max(.72f * level, h[0]), 1.f, 3.5f) : 1.f;
            active |= drop[band] > 0 || gain[band] > 1;
        }
        history.active = true;
        auto smooth = [](std::array<float, bands> &a) {
            auto b = a;
            for (int i = 0; i < bands; ++i)
                a[i] = .25f * (b[std::max(i - 1, 0)] + 2 * b[i] + b[std::min(i + 1, bands - 1)]);
        };
        smooth(gain);
        smooth(drop);
        across = float(bands) / gray.cols;
        along = 1.f / (.32f * gray.rows);
    }

    // Bake the smooth illumination surface once per frame. Add a
    // duplicated outer knot on each side so the inner loop only needs
    // one bilinear evaluation, even at the edge of the sensor.
    static constexpr int steps = 64;
    struct Cell { float base, du, dv, duv; };
    Cell grid[bands + 1][steps];
    float advance = 0;

    void bake(int rows) {
        advance = float(steps) / rows;
        std::array<float, steps + 1> left{}, right{};
        for (int i = 0; i <= bands; ++i) {
            const int k = std::min(i, bands - 1);
            for (int j = 0; j <= steps; ++j) {
                const float y = j / advance - .5f;
                const float t = std::max(0.f, (y + .5f) * along - .655f / .32f);
                const float adjust = 1 + bounded(correction[k] + slope[k] * y, -.14f, .14f);
                right[j] = std::min(4.f, gain[k] * adjust / (1 - drop[k] * (linear ? t : t * t)));
            }
            if (!i)
                left = right;
            for (int j = 0; j < steps; ++j) {
                const float dv = left[j + 1] - left[j];
                grid[i][j] = {left[j], right[j] - left[j], dv, right[j + 1] - right[j] - dv};
            }
            left = right;
        }
    }

    float apply(float x, float y, float v) const {
        // x and y are clamped sensor coordinates, never canvas extents.
        const float u = (x + .5f) * across + .5f;
        const float t = (y + .5f) * advance;
        const int i = int(u), j = int(t);
        const auto &cell = grid[i][j];
        const float k = cell.base + (t - j) * cell.dv +
                        (u - i) * (cell.du + (t - j) * cell.duv);
        const float lit = v * k;
        if (lit <= 216 || k <= 1)
            return lit;
        // Compress only amplified highlights; preserve white and black.
        return 216 + (lit - 216) * 39 / (255 * k - 216);
    }
};

// Estimate paper brightness in sensor coordinates for newly exposed pixels.
struct FieldLight {
    std::array<uint8_t, 256> base;
    PaperLightGrid gain;
    float sx = 0, sy = 0;

    // The first 40% keeps the global curve. Sensor bands at
    // the advancing edge are narrower to resolve its bright outer lip.
    static int boundary(int column, int width) {
        if (column == 25)
            return width;
        if (column == 24)
            return width - width / 160;
        return (16 + column) * width / 40;
    }

    void prepare(const cv::Mat &gray, const penchat_scan::DarkPaperTone &tone,
                 PaperLightHistory &state) {
        base = tone.lookupTable();
        if (!tone.enabled() || tone.paper >= 120 || gray.cols < 160 || gray.rows < 120) {
            state = {};
            return;
        }

        PaperLightGrid paper;
        unsigned shaded = 0;
        for (int y = 0; y < 16; ++y) {
            auto &row = paper[y];
            for (int x = 0; x < 25; ++x) {
                penchat_scan::PaperHistogram hist;
                const int left = boundary(x, gray.cols), right = boundary(x + 1, gray.cols);
                const int pitch = x < 23 ? 4 : 1;
                for (int j = y * gray.rows / 16 + 1; j < (y + 1) * gray.rows / 16; j += 3) {
                    const auto *line = gray.ptr<uint8_t>(j);
                    for (int i = left; i < right; i += pitch)
                        hist.add(line[i]);
                }
                row[x] = hist.percentile(82);
            }
            if (row[23] >= 16 && row[23] * 5 < row[12] * 4 && row[18] > row[23])
                ++shaded;
        }

        // Require evidence across rows before activating. A dark box
        // entering the image must not switch the entire correction off.
        if (shaded < 5 && !state.active)
            return;
        auto &history = state.white;
        for (size_t y = 0; y < history.size(); ++y)
            for (size_t x = 0; x < history[y].size(); ++x) {
                auto &p = history[y][x];
                const float sample = paper[y][x];
                // Fresh paper reveals the lamp more reliably than a run of
                // letters. Let the estimate fall slowly when ink passes.
                if (!state.active)
                    p = sample;
                else
                    p += (sample - p) * (sample > p ? .45f : .015f);
            }
        state.active = true;
        sx = 40.f / gray.cols;
        sy = 16.f / gray.rows;
        for (int y = 0; y < 16; ++y) {
            auto &row = paper[y];
            for (int x = 0; x < 25; ++x) {
                float sum = 0;
                for (int j = -1; j <= 1; ++j) {
                    const auto &r = history[bounded(y + j, 0, 15)];
                    const float smooth =
                        x >= 23 ? r[x] : (r[std::max(0, x - 1)] + 2 * r[x] + r[x + 1]) * .25f;
                    sum += smooth * (j ? 1 : 2);
                }
                row[x] = sum * .25f;
            }
            // Give all columns a common white point within each row,
            // leaving headroom for the darkest part of the edge.
            const float target = std::min(.84f * tone.target, 3.9f * std::min(row[22], row[23]));
            for (int x = 0; x < 25; ++x)
                gain[y][x] = bounded(target / std::max(16.f, row[x]), 1.f, 4.f);
        }
    }

    float apply(float x, float y, int v) const {
        float u = (x + .5f) * sx - 16.5f;
        if (u <= 0)
            return base[v];
        // Last two sample centres are 22.875 and 23.375 coarse cells.
        if (u > 22.f)
            u = u <= 22.875f ? 22.f + (u - 22.f) / .875f : std::min(24.f, 23.f + (u - 22.875f) * 2.f);
        const float t = bounded((y + .5f) * sy - .5f, 0.f, 15.f);
        const int i = std::min(23, int(u)), j = std::min(14, int(t));
        auto along = [&](int row) {
            return gain[row][i] + (u - i) * (gain[row][i + 1] - gain[row][i]);
        };
        const float top = along(j);
        const float g = top + (t - j) * (along(j + 1) - top);
        const float level = g * v;
        // A monotone shoulder preserves highlights. No offset at black.
        float corrected = level;
        if (level > 216)
            corrected = 216 + (level - 216) * 34.f / (level - 182);
        else if (level < 160)
            corrected -=
                .10f * level * (1.f - level / 160.f); // Retain dark stroke contrast after gain.
        if (u >= 8)
            return corrected;
        return base[v] + u * .125f * (corrected - base[v]);
    }
};

// Residual illumination after the optical profile. Track paper in sensor
// coordinates, before ownership of a strip passes to the canvas. This
// surface never changes matching thumbnails, exposure or stored frames.
struct PaperShade {
    using Grid = std::array<std::array<float, 8>, 8>;
    Grid gain;
    float sx = 0, sy = 0;
    bool active = false;

    template<class Light>
    void prepare(const cv::Mat &image, Grid &history, Light corrected) {
        if (image.cols < 96 || image.rows < 96)
            return;
        const auto &paper = history;
        sx = 8.f / image.cols;
        sy = 12.f / image.rows;
        int dim = 0;
        for (int j = 0; j < 8; ++j)
            for (int i = 0; i < 8; ++i) {
                penchat_scan::PaperHistogram sample;
                for (int v = 1; v < 16; v += 2) {
                    const int y = ((j < 2 ? 3 * (16 * j + v) : 64 + 16 * j + v) * image.rows) / 192;
                    auto row = image.ptr<uint8_t>(y);
                    for (int u = 1; u < 16; u += 2)
                        sample.add(row[(16 * i + u) * image.cols / 128]);
                }
                const float level = corrected((i + .5f) / sx - .5f, (j < 2 ? 3 * (j + .5f) : 4 + j + .5f) / sy - .5f,
                                              sample.percentile(87));
                auto &p = history[j][i];
                // Ink or a printed panel can occupy a whole cell. Prefer
                // fresh highlights, and decay the white estimate gradually.
                if (p == 0)
                    p = level;
                else
                    p += (level - p) * (level > p ? .62f : .16f);
                dim += p >= 16 && p < 150;
            }
        if (dim < 8)
            return;
        for (int j = 0; j < 8; ++j)
            for (int i = 0; i < 8; ++i) {
                float sum = 0, high = 0;
                for (int y = -1; y <= 1; ++y)
                    for (int x = -1; x <= 1; ++x) {
                        const float v = paper[bounded(j + y, 0, 7)][bounded(i + x, 0, 7)];
                        sum += v * (y ? 1 : 2) * (x ? 1 : 2);
                        high = std::max(high, v);
                    }
                // A bright neighbour bounds the gain in dark printed cells.
                const float white = std::max(sum / 16, .67f * high);
                const float weight = bounded((160 - white) / 46, 0.f, 1.f) *
                                     bounded((white - 10) / 14, 0.f, 1.f);
                gain[j][i] = 1 + weight * (204 / std::max(31.5f, white) - 1);
                active |= gain[j][i] > 1;
            }
    }

    float apply(float x, float y, float value) const {
        const float u = bounded((x + .5f) * sx - .5f, -.45f, 7.45f);
        const float pos = (y + .5f) * sy;
        const float v = bounded((pos < 6 ? pos / 3 : pos - 4) - .5f, -.45f, 7.45f);
        const int i = std::min(int(u), 6), j = std::min(int(v), 6);
        auto row = [&](int k) { return gain[k][i] + (u - i) * (gain[k][i + 1] - gain[k][i]); };
        const float top = row(j), k = std::min(6.5f, top + (v - j) * (row(j + 1) - top));
        if (k <= 1)
            return value;
        const float lit = k * value;
        if (lit > 208)
            return 208 + (lit - 208) * 47 / (255 * k - 208);
        // Reduce gain close to black. Keep this curve monotone even at
        // maximum compensation and continuous at the highlight shoulder.
        return lit - .18f * (lit - value) * (1 - lit / 208);
    }
};
// A tilted sensor can agree near the centre but miss a horizontal
// stroke by several pixels at the advancing rim. Measure transverse error
// directly against the overlap. Only newly uncovered pixels are resampled.
struct RimAlignment {
    static constexpr int capacity = UprightLight::bands;
    std::array<float, capacity> offset{}, along{}, end{}, inverse{};
    std::array<bool, capacity> certain{};
    int bands = capacity;
    bool active = false;
    float across = 0;

    // A vertical rule has no unique match along its length. Measure
    // only the normal displacement of a single ink valley with visible
    // paper on both sides. Repeated rules and text must abstain.
    template<class Read>
    bool verticalRule(const cv::Mat &gray, bool turned, int k, int first, int last, int edge,
                      Read read) {
        constexpr int reach = 9;
        const int extent = turned ? gray.rows : gray.cols;
        if (edge < 22 || edge + 14 >= extent)
            return false;
        auto valley = [](const float *row, int n) {
            const float low = *std::min_element(row, row + n);
            const float high = *std::max_element(row, row + n);
            if (high < 110 || high - low < 50 || low > high * .68f)
                return -1.f;
            const float cut = low + .55f * (high - low);
            int start = -1, end = -1;
            float ink = 0, moment = 0;
            for (int i = 0; i < n; ++i) {
                if (row[i] >= cut)
                    continue;
                if (start < 0)
                    start = i;
                else if (end + 1 != i)
                    return -1.f;
                end = i;
                ink += high - row[i];
                moment += i * (high - row[i]);
            }
            if (start < 2 || end + 1 >= n || end - start > 8)
                return -1.f;
            return moment / ink;
        };
        float shift[7];
        int votes = 0;
        for (int i = 0; i < 7; ++i) {
            const int x = first + (last - first) * (2 * i + 1) / 14;
            float old[18], fresh[18 + 2 * reach];
            int n = 0;
            while (n < 18 && read(x, edge - 13 + n, old[n]))
                ++n;
            if (n < 12)
                continue;
            const float a = valley(old, n);
            if (a < 0)
                continue;
            for (int j = 0; j < n + 2 * reach; ++j) {
                const int y = edge - 13 - reach + j;
                fresh[j] = turned ? gray.ptr<uint8_t>(y)[x] : gray.ptr<uint8_t>(x)[y];
            }
            const float b = valley(fresh, n + 2 * reach);
            if (b >= 0 && std::abs(b - reach - a) <= reach)
                shift[votes++] = b - reach - a;
        }
        if (votes < 4)
            return false;
        std::nth_element(shift, shift + votes / 2, shift + votes);
        const float middle = shift[votes / 2];
        int agree = 0;
        for (int i = 0; i < votes; ++i)
            agree += std::abs(shift[i] - middle) <= 1;
        if (agree < 4 || agree * 4 < votes * 3 || std::abs(middle) < .65f)
            return false;
        along[k] = middle;
        return true;
    }

    // A tilted sensor moves ink along the sweep as well as across it.
    // Compare a small strip of the already painted page to the new frame.
    // A flat strip, a repeating peak or an ambiguous match leaves the
    // transverse-only estimator in control.
    template<class Read>
    bool joint(const cv::Mat &gray, bool turned, int k, int first, int last, int edge,
               int radius, Read read, bool wide = false, bool tilted = false, int direction = 1) {
        struct Point { const uint8_t *p; float value; };
        std::array<Point, 256> points;
        int count = 0;
        float sum = 0, square = 0;
        const int stride = int(gray.step);
        const int dx = turned ? 1 : stride, dy = turned ? stride : 1;
        // A six-pixel-wide sliver of a numeral can also match the
        // adjacent numeral. Include its shoulder and the next rule,
        // without increasing the sample budget (8 x 32).
        const int extent = turned ? gray.rows : gray.cols;
        if (wide && (edge < 40 || extent - edge < 14))
            return false;
        // A badly skewed column may lose more than half a digit. Search
        // farther only with enough real overlap on both sides. Spread
        // queries across a wider shoulder instead of increasing their count.
        constexpr int maxReach = 28;
        if (tilted) {
            // Allow the row of ink to move transversely by up to a
            // whole character. Keep both refinement neighbours in view.
            const int width = turned ? gray.cols : gray.rows;
            radius = std::min(maxReach, 2 * radius);
            first = std::max(first, radius + 2);
            last = std::min(last, width - radius - 2);
        }
        const int reach = wide ? std::min({maxReach, (extent - edge - 2) / 2 * 2,
                                            std::max(8, extent / 24 * 2)}) : 6;
        // A small optical field needs denser samples, not a different
        // matcher. Bound both grids by the same fixed sample array.
        const int pitch = std::max(2, wide ? (last - first + 23) / 24 : (last - first + 39) / 40);
        const int depth = wide ? std::min(edge - reach - 2, 30) : 12;
        if (last <= first) return false;
        for (int d = 2; d <= depth; d += wide ? 4 : 2)
            for (int x = first; x < last; x += pitch) {
                const int y = edge - direction * d;
                if (y < reach + 1 || y >= extent - reach - 1)
                    continue;
                float prior;
                if (!read(x, y, prior))
                    continue;
                sum += prior;
                square += prior * prior;
                points[count++] = {gray.data + x * dx + y * dy, prior};
            }
        if (count < 60)
            return false;
        const double mean = sum / count, energy = square - mean * sum;
        if (energy < 120 * count)
            return false;
        const auto score = [&](int i, int j) {
            int s = 0, q = 0;
            float ab = 0;
            const int move = i * dx + j * dy;
            for (int n = 0; n < count; ++n) {
                int v = points[n].p[move];
                s += v;
                q += v * v;
                ab += v * points[n].value;
            }
            const double norm = q - double(s) * s / count;
            return norm < 60 * count ? -1. : (ab - mean * s) / std::sqrt(norm * energy);
        };
        const double zero = score(0, 0);
        if (zero > .97) {
            certain[k] = true;
            return true;
        }
        double best = -1;
        int x = 0, y = 0;
        double coarse[maxReach + 1][maxReach + 1];
        // Gather nearby candidates together; each inner iteration shares
        // its source address and registered value across the whole row.
        const int axis = turned ? radius : reach;
        const int other = turned ? reach : radius;
        for (int v = -other; v <= other; v += 2) {
            int sums[maxReach + 1]{}, squares[maxReach + 1]{};
            float products[maxReach + 1]{};
            for (int n = 0; n < count; ++n) {
                const auto *line = points[n].p + v * stride - axis;
                const auto a = points[n].value;
                for (int k = 0; k <= axis; ++k) {
                    const int b = line[k * 2];
                    sums[k] += b;
                    squares[k] += b*b;
                    products[k] += b*a;
                }
            }
            for (int k = 0; k <= axis; ++k) {
                const int u = 2*k - axis, i = turned ? u : v, j = turned ? v : u;
                const double norm = squares[k] - double(sums[k])*sums[k]/count;
                const double value = norm < 60*count ? -1. :
                    (products[k] - mean*sums[k])/std::sqrt(norm*energy);
                coarse[(j + reach) / 2][(i + radius) / 2] = value;
                if (value > best) {
                    x = i; y = j; best = value;
                }
            }
        }
        if (best < .60)
            return false;
        const int a = x, b = y;
        for (int j = b - 1; j <= b + 1; ++j)
            for (int i = a - 1; i <= a + 1; ++i) {
                double value = score(i, j);
                if (value > best) {
                    x = i; y = j; best = value;
                }
            }
        if (best < (wide ? .89 : .81) || best < zero + (wide ? .12 : .06) || std::abs(x) >= radius || std::abs(y) > reach)
            return false;
        for (int j = -reach; j <= reach; j += 2)
            for (int i = -radius; i <= radius; i += 2)
                if ((std::abs(i - x) > 3 || std::abs(j - y) > 3) &&
                    coarse[(j + reach) / 2][(i + radius) / 2] > best - .08)
                    return false;
        auto delta = [&](int u, int v) {
            const double l = score(x - u, y - v), r = score(x + u, y + v);
            return best >= std::max(l, r) && 2 * best - l - r > .015
                   ? .5 * (r - l) / (2 * best - l - r) : 0.;
        };
        if (wide && std::abs(y) < 6 && (!tilted || std::abs(x) < radius / 2))
            return false;
        certain[k] = true;
        offset[k] = x + delta(1, 0);
        along[k] = y + delta(0, 1);
        return true;
    }

    template<class Read>
    void measure(const cv::Mat &gray, bool turned, bool replace, Read read) {
        // Use optical coordinates regardless of the physical sensor orientation.
        const int width = turned ? gray.cols : gray.rows;
        const int height = turned ? gray.rows : gray.cols;
        if (width < 96 || height < 96)
            return;
        constexpr int limit = 16;
        const int radius = bounded(width / 44, 4, limit);
        constexpr int pitch = 2;
        const int stride = turned ? 1 : int(gray.step);
        // Scale work with the available optical samples. Tiny fields
        // cannot supply twelve independent strips of printed texture.
        bands = bounded(width / 32, 4, capacity);
        across = float(bands) / width;
        for (int k = 0; k < bands; ++k) {
            const int first = std::max(radius + 2, k * width / bands - radius);
            const int last = std::min(width - radius - 2, (k + 1) * width / bands + radius);
            // The older blending path changes ownership at 35/160 of
            // the view. Underlays instead use the observed coverage mask.
            int edge = 35 * height / 160;
            if (!replace) {
                int stops[5], n = 0;
                for (int i = 0; i < 5; ++i) {
                    int x = first + (2 * i + 1) * (last - first) / 10;
                    float prior;
                    for (int y = height - 3; y >= height / 3; y -= 4)
                        if (read(x, y, prior)) {
                            stops[n++] = y;
                            break;
                        }
                }
                if (n < 3)
                    continue;
                std::nth_element(stops, stops + n / 2, stops + n);
                edge = stops[n / 2];
            }
            if (edge < 14 || height - edge < (width < 320 ? 5 : 9))
                continue;
            if (replace || (!joint(gray, turned, k, first, last, edge, radius, read) &&
                    !verticalRule(gray, turned, k, first, last, edge, read) &&
                    !joint(gray, turned, k, first, last, edge, radius, read, true) &&
                    (radius < 6 || !joint(gray, turned, k, first, last, edge, radius, read, true, true)))) {
                struct Match { double xx = 0, xy = 0; };
                std::array<Match, limit * 2 + 1> scores{};
                double yy = 0;
                unsigned supported = 0;
                for (int depth : {3, 5, 7, 9}) {
                    const int y = edge - depth;
                    double strength = 0;
                    for (int x = first; x < last; x += pitch) {
                        float a, b;
                        if (!read(x - 2, y, a) || !read(x + 2, y, b))
                            continue;
                        const auto *centre = turned ? gray.ptr<uint8_t>(y) + x : gray.ptr<uint8_t>(x) + y;
                        const float prior = bounded(b - a, -96.f, 96.f);
                        strength += prior * prior;
                        for (int i = -radius; i <= radius; ++i) {
                            const int d = bounded(int(centre[(i + 2) * stride]) - centre[(i - 2) * stride], -96, 96);
                            auto &s = scores[radius + i];
                            s.xx += d * d;
                            s.xy += d * prior;
                        }
                    }
                    yy += strength;
                    supported += strength > 680;
                }
                if (supported < 3)
                    continue;
                std::array<double, limit * 2 + 1> corr{};
                for (unsigned i = 0; i < scores.size(); ++i)
                    if (scores[i].xx > 1600)
                        corr[i] = scores[i].xy / std::sqrt(scores[i].xx * yy);
                const int p = std::max_element(corr.begin(), corr.begin() + 2 * radius + 1) - corr.begin();
                if (!p || p == 2 * radius || corr[p] < .78 || corr[p] < corr[radius] + .04)
                    continue;
                double other = 0;
                for (int i = 0; i <= 2 * radius; ++i)
                    if (std::abs(i - p) > 2)
                        other = std::max(other, corr[i]);
                const double curvature = 2 * corr[p] - corr[p - 1] - corr[p + 1];
                if (other > corr[p] - .12 || curvature < .02)
                    continue;
                offset[k] = p - radius + .5 * (corr[p + 1] - corr[p - 1]) / curvature;
            }
            // Fade over the newly exposed strip. Never feed a local
            // correction back into the next frame's camera transform.
            // The overlap search samples every four rows. Keep the measured
            // shift across that uncertainty before tapering it to zero.
            // Keep a remeasured character whole before relaxing the offset.
            if (along[k] == 0 && offset[k] == 0)
                continue;
            const bool displaced = std::abs(along[k]) >= 6 || std::abs(offset[k]) > radius;
            const int hold = displaced && height - edge >= 48 ? 14 : 4;
            const float span = std::max(24, (replace ? height / 4 : height) - edge - hold);
            end[k] = edge + hold + span;
            inverse[k] = 1.f / span;
            active = true;
        }
        // A large offset in just one band can be the neighbouring
        // digit. Require support from a second, independently sampled
        // band, and bridge an unsupported band only between agreeing fits.
        if (active && !replace) {
            const auto measured = along;
            const auto transverse = offset;
            for (int i = 0; i < bands; ++i) {
                auto agrees = [&](int j) {
                    return j >= 0 && j < bands && certain[j] &&
                           std::abs(transverse[j]-transverse[i]) <= 4 &&
                           std::abs(measured[j]-measured[i]) <= 4;
                };
                // A coherent diagonal offset across several bands is a
                // displaced row. Preserve the first stroke at full shift,
                // then decay over the remaining strip, not across the digit.
                if (certain[i] && std::abs(transverse[i]) >= 6 && std::abs(transverse[i]) <= radius &&
                    std::abs(measured[i]) < 6 && inverse[i] > 0 && inverse[i] <= 1.f / 44) {
                    auto sameRow = [&](int j) {
                        return agrees(j) && std::abs(transverse[i]-transverse[j]) < 1.5f &&
                               std::abs(measured[i]-measured[j]) < 1.5f;
                    };
                    int support = 0;
                    for (int j = 0; j < bands; ++j)
                        support += sameRow(j);
                    if (support >= bands / 2)
                        inverse[i] = 1.f / (1.f / inverse[i] - 10);
                }
                if (std::abs(transverse[i]) > radius && !agrees(i-1) && !agrees(i+1)) {
                    along[i] = offset[i] = 0;
                } else if (std::abs(measured[i]) > 12) {
                    if ((i == 0 || !certain[i-1] || std::abs(measured[i-1]-measured[i]) > 3) &&
                        (i+1 == bands || !certain[i+1] || std::abs(measured[i+1]-measured[i]) > 3))
                        along[i] = offset[i] = 0;
                } else if (!certain[i] && i > 0 && i+1 < bands && certain[i-1] && certain[i+1] &&
                           std::abs(measured[i-1]-measured[i+1]) < 2 &&
                           std::abs(measured[i-1]) >= 4 && std::abs(measured[i-1]) <= 12) {
                    along[i] = .5f * (measured[i-1]+measured[i+1]);
                    if (!inverse[i]) {
                        end[i] = (end[i-1]+end[i+1]) * .5f;
                        inverse[i] = (inverse[i-1]+inverse[i+1]) * .5f;
                    }
                }
            }
        }
    }

    // When a tilted pen uncovers paper along a long side, the forward
    // seam is not the ownership boundary there. Probe from the outside
    // in, then use the same two-axis residual fit with transposed axes.
    template<class Read>
    void measureSide(const cv::Mat &gray, bool turned, int sign, Read read) {
        const int length = turned ? gray.rows : gray.cols;
        const int width = turned ? gray.cols : gray.rows;
        bands = bounded(length / 40, 4, capacity);
        across = float(bands) / length;
        const int radius = bounded(length / 40, 6, 12);
        for (int k = 0; k < bands; ++k) {
            const int centre = (2 * k + 1) * length / (2 * bands);
            auto index = [&](int d) { return sign > 0 ? width - 1 - d : d; };
            float prior;
            if (read(index(1), centre, prior))
                continue;
            int d = 3;
            while (d < width / 5 && !read(index(d), centre, prior))
                d += 4;
            if (d >= width / 5)
                continue;
            const int edge = index(d);
            const int half = std::max(16, length / bands);
            const int first = std::max(radius + 2, centre - half);
            const int last = std::min(length - radius - 2, centre + half);
            if (!joint(gray, !turned, k, first, last, edge, radius,
                       [&](int i, int j, float &value) { return read(j, i, value); },
                       false, false, sign))
                continue;
            if (!offset[k] && !along[k])
                continue;
            // Keep the correction through the first few exposed rows.
            // No change to existing pixels or to the next camera pose.
            const float span = std::max(12, d - 8);
            end[k] = edge * sign + 8 + span;
            inverse[k] = 1.f / span;
            active = true;
        }
    }

    cv::Point2f shift(float x, float y) const {
        const float u = bounded((x + .5f) * across - .5f, 0.f, float(bands - 1));
        const int i = std::min(int(u), bands - 2);
        auto value = [&](int k) { return cv::Point2f(offset[k], along[k]) * bounded((end[k] - y) * inverse[k], 0.f, 1.f); };
        const float fraction = bounded(3 * (u - i) - 1, 0.f, 1.f);
        return value(i) + fraction * (value(i + 1) - value(i));
    }
};
// All inputs use optical coordinates here: across the line, then
// along the sweep. Only convert back to sensor coordinates at sampling.
struct SeamField {
    RimAlignment front, low, high;
    int width = 0;
    bool active = false;

    template<class Read>
    void measure(const cv::Mat &gray, bool turned, bool replace, Read read) {
        width = turned ? gray.cols : gray.rows;
        front.measure(gray, turned, replace, read);
        if (!replace) {
            low.measureSide(gray, turned, -1, read);
            high.measureSide(gray, turned, 1, read);
        }
        active = front.active || low.active || high.active;
    }

    cv::Point2f shift(float x, float y) const {
        const bool lower = x < width * .5f;
        const auto &side = lower ? low : high;
        if (side.active && (lower ? x : width - 1 - x) < width * .20f) {
            const auto d = side.shift(y, lower ? -x : x);
            if (d.x != 0 || d.y != 0)
                return {d.y, d.x};
        }
        return front.active ? front.shift(x, y) : cv::Point2f{};
    }
};
} // namespace

// A stationary housing can make an otherwise empty end candidate pass
// the general ink test. Only apply this to the provisional last frame,
// never to a submitted frame or an intermediate paper-grain observation.
bool emptyPaperEndpoint(const cv::Mat &raw) {
    PaperAperture aperture;
    aperture.prepare(raw);
    if (!aperture.active)
        return false;
    cv::Mat paper;
    cv::resize(raw, paper, {160, 120}, 0, 0, cv::INTER_AREA);
    unsigned strokes = 0;
    std::array<int, 120> across{};
    for (int x = PaperAperture::railEnd / 4 + 2; x < paper.cols - 2; ++x) {
        const int start = (aperture.top[4 * x] + 3) / 4 + 2;
        const int end = aperture.bottom[4 * x] / 4 - 2;
        int along = 0;
        for (int y = start; y <= end; ++y) {
            const auto *row = paper.ptr<uint8_t>(y);
            const int contrast = 4 * row[x] - row[x - 2] - row[x + 2] -
                                 paper.ptr<uint8_t>(y - 2)[x] - paper.ptr<uint8_t>(y + 2)[x];
            // A thin rule split over two area samples can have weak
            // curvature but remains coherent across neighbouring cells.
            const int sign = contrast > 14 ? 1 : contrast < -14 ? -1 : 0;
            across[y] = sign * across[y] > 0 ? across[y] + sign : sign;
            along = sign * along > 0 ? along + sign : sign;
            if (std::abs(along) >= 9 || std::abs(across[y]) >= 9 ||
                std::abs(contrast) > 65 || (std::abs(contrast) > 32 && ++strokes >= 20))
                return false;
        }
    }
    return true;
}

bool MemoryCanvas::draw(const cv::Mat &gray, const cv::Matx33d &h, const cv::Matx33d &toSmall,
                        bool first, const penchat_scan::DarkPaperTone *underlayTone, bool preserveOverlap,
                        bool brightenPaper, bool linearEdgeLight, bool nativeUnderlay,
                        bool compensateShade, bool enhancePrint) {
    // Keep the first calibrated observation. Only the full-field camera
    // passes a tone map and needs housing masking / seam exposure tracking.
    if (edges_.size())
        edges_.clear();
    // A native portrait crop shares first-observation ownership, but its
    // advancing edge is not along the rotated sensors' illumination axis.
    const bool underlay = preserveOverlap || nativeUnderlay || underlayTone;
    // Keep the advancing edge visible, including the final letter on
    // release. Where a subsequent exposure also covers it, prefer a
    // less oblique view of the paper over the outer optical lip.
    constexpr uint8_t leading = 2;
    const int inset = underlayTone && compensateShade && gray.cols >= 320 && gray.rows >= 96
                          ? gray.cols / 8 : 0;
    // Do not replace ink or moving shadows. A blank margin is provisional
    // only where visible structure stops at a flat, bright strip. Require
    // the *entire* cell to be featureless, including one-pixel table rules.
    std::array<bool, 24> washed{};
    bool revisit = false;
    if (inset) {
        for (int k = 0; k < int(washed.size()); ++k) {
            int low = 255, high = 0, before = 255;
            const int edge = gray.cols - inset;
            const int end = ((k + 1) * gray.rows + 23) / 24;
            for (int y = (k * gray.rows + 23) / 24; y < end; ++y) {
                const auto *row = gray.ptr<uint8_t>(y);
                for (int x = edge; x < gray.cols; ++x) {
                    low = std::min(low, int(row[x]));
                    high = std::max(high, int(row[x]));
                }
                for (int x = edge - inset; x < edge; x += 2)
                    before = std::min(before, int(row[x]));
            }
            washed[k] = low >= 40 && high - low <= std::max(10, low / 6) &&
                        before < low * .72f;
            revisit |= washed[k];
        }
    }
    const double determinant = cv::determinant(h);
    if (!std::isfinite(determinant) || std::abs(determinant) < 1e-12)
        throw std::runtime_error("singular_geometry");
    auto map = [](const cv::Matx33d &a, double x, double y) {
        auto v = a * cv::Vec3d(x, y, 1);
        if (std::abs(v[2]) < 1e-9)
            throw std::runtime_error("projective_horizon");
        return cv::Point2d(v[0] / v[2], v[1] / v[2]);
    };
    double minx = 1e30, miny = 1e30, maxx = -1e30, maxy = -1e30, sign = 0;
    for (auto p : {cv::Point2d(-.5, -.5), cv::Point2d(gray.cols - .5, -.5),
                   cv::Point2d(gray.cols - .5, gray.rows - .5), cv::Point2d(-.5, gray.rows - .5)}) {
        double z = h(2, 0) * p.x + h(2, 1) * p.y + h(2, 2);
        if (!std::isfinite(z) || std::abs(z) < 1e-8 || (sign && sign * z < 0))
            throw std::runtime_error("projective_horizon");
        sign = z;
        auto q = map(h, p.x, p.y);
        minx = std::min(minx, q.x);
        miny = std::min(miny, q.y);
        maxx = std::max(maxx, q.x);
        maxy = std::max(maxy, q.y);
    }
    if (!std::isfinite(minx) || !std::isfinite(maxx) || !std::isfinite(miny) ||
        !std::isfinite(maxy) ||
        std::max({std::abs(minx), std::abs(maxx), std::abs(miny), std::abs(maxy)}) > 1000000)
        throw std::runtime_error("geometry_out_of_range");
    int x0 = int(std::ceil(minx - 1e-7)), x1 = int(std::floor(maxx + 1e-7)),
        y0 = int(std::ceil(miny - 1e-7)), y1 = int(std::floor(maxy + 1e-7));
    std::size_t count = std::size_t(divide(x1) - divide(x0) + 1) * (divide(y1) - divide(y0) + 1);
    // Preserve the previous per-frame geometry sanity bound. This limits a
    // pathological warp, not the accumulated canvas or process memory.
    if (count > 8192) throw std::runtime_error("geometry_out_of_range");
    if (count > std::numeric_limits<std::size_t>::max() / 256 ||
        *budget_->reason(count * 256))
        return false;
    // Reserve all new tiles before touching pixels; a capacity failure never
    // leaves a half-painted accepted frame. Cold tile decoding uses scratch.
    std::vector<std::pair<int, int>> added;
    // Pin only the touched tiles, including those outside the hot set.
    // Store keys because a failed allocation may remove newly inserted tiles.
    const int left = divide(x0), right = divide(x1), top = divide(y0), bottom = divide(y1);
    struct Pins {
        decltype(tiles_) &tiles;
        int left, right, top, bottom;
        void mark(bool value) {
            for (int y = top; y <= bottom; ++y)
                for (int x = left; x <= right; ++x) {
                    auto it = tiles.find({x,y});
                    if (it != tiles.end()) it->second->pinned = value;
                }
        }
        ~Pins() { mark(false); }
    } pins{tiles_, left, right, top, bottom};
    added.reserve(count);
    pins.mark(true);
    for (int ty = divide(y0); ty <= divide(y1); ++ty)
        for (int tx = divide(x0); tx <= divide(x1); ++tx) {
            auto key = std::make_pair(tx, ty);
            if (!tiles_.count(key)) {
                if (!room(hotBytes + 256)) {
                    for (auto k : added)
                        tiles_.erase(k);
                    return false;
                }
                auto t = std::make_unique<Tile>(budget_);
                t->pinned = true;
                try {
                    t->hot.allocate(hotBytes, budget_, budget_->canvas);
                } catch (const std::bad_alloc &) {
                    for (auto k : added)
                        tiles_.erase(k);
                    return false;
                }
                tiles_.emplace(key, std::move(t));
                added.push_back(key);
            }
        }
    ContactCorner corner;
    if (nativeUnderlay)
        corner.detect(gray);
    ContactLight contact;
    if (nativeUnderlay)
        contact.prepare(gray, paperHistory_);
    UprightLight upright;
    const bool calibrated = preserveOverlap && !underlayTone;
    if (calibrated)
        upright.prepare(gray, paperHistory_, brightenPaper, linearEdgeLight);
    FieldLight light;
    PaperAperture aperture;
    if (underlayTone) {
        aperture.prepare(gray);
        light.prepare(gray, *underlayTone, paperHistory_);
    }
    cv::Matx33d inv = h.inv();
    // The mapped aperture is convex. A conservative span excludes the
    // fixed housing before searching the mask, keeping earlier overlaps
    // on the fast path even when the bounding box starts off the paper.
    std::array<double, T> lo, hi;
    std::array<cv::Point2d, 7> outline;
    if (aperture.active) {
        const int rail = PaperAperture::railEnd - 1, mid = PaperAperture::clearStart;
        const double rightEdge = gray.cols - .5, endRow = gray.rows - .5;
        outline = {map(h, rail, 51),          map(h, mid, -.5),    map(h, rightEdge, -.5),
                   map(h, rightEdge, endRow), map(h, mid, endRow), map(h, rail, 398),
                   map(h, rail, 51)};
    }
    for (int ty = divide(y0); ty <= divide(y1); ++ty)
        for (int tx = divide(x0); tx <= divide(x1); ++tx) {
            auto &t = *tiles_.at({tx, ty});
            if (!heat(t)) {
                for (auto k : added)
                    tiles_.erase(k);
                return false;
            }
        }
    if (upright.active)
        upright.bake(gray.rows);
    auto corrected = [&](float x, float y, float v) {
        if (underlayTone)
            return light.apply(x, y, bounded(int(v + .5f), 0, 255));
        if (contact.active)
            return contact.apply(x, y, v);
        if (upright.active)
            return upright.apply(x, y, v);
        return v;
    };
    auto printLevel = [enhancePrint](float v) {
        // A monotone shoulder keeps faint text distinct from the
        // brightest paper without amplifying clipped strips.
        if (!enhancePrint || v <= 0)
            return v;
        if (v <= 96)
            return v * .3125f;
        if (v <= 160)
            return 30.f + (v - 96.f) * .75f;
        if (v <= 240)
            return 78.f + (v - 160.f) * 2.f;
        return 238.f + (v - 240.f) * (17.f / 15.f);
    };
    PaperShade shade;
    if (compensateShade)
        shade.prepare(gray, shadeHistory_, corrected);
    if (calibrated && shade.active && !upright.active) {
        upright.active = true;
        upright.bake(gray.rows);
    }
    SeamField rim;
    const bool turned = !nativeUnderlay && !underlayTone;
    const bool alignRim = compensateShade && gray.cols >= 96 && gray.rows >= 96;
    if (!first && ((aperture.active && light.sx > 0) || upright.active || alignRim)) {
        const int bands = calibrated ? UprightLight::bands : 16;
        const int extent = calibrated ? gray.rows : gray.cols;
        // Match only the low-frequency brightness of newly exposed paper to
        // the existing sheet. Registered ink and previous pixels stay intact.
        std::array<float, 16> change{}, edge{};
        // A short horizontal walk typically stays in one pinned hot tile.
        int lastTx = right + 1, lastTy = bottom + 1;
        const uint8_t *p = nullptr;
        auto priorAt = [&](int x, int y, float &value) {
            const auto q = map(h, x, y);
            const int u = int(std::round(q.x)), v = int(std::round(q.y));
            if (u < x0 || v < y0 || u > x1 || v > y1)
                return false;
            const int tx = divide(u), ty = divide(v);
            if (tx != lastTx || ty != lastTy) {
                p = tiles_.at({tx, ty})->hot.bytes();
                lastTx = tx;
                lastTy = ty;
            }
            const int k = (v - ty * T) * T + u - tx * T;
            if (!p[N * 4 + k])
                return false;
            value = reinterpret_cast<const float *>(p)[k];
            return true;
        };
        if (alignRim)
            rim.measure(gray, turned, !underlay, [&](int x, int y, float &v) {
                if (aperture.active && (x < aperture.top[y] || x > aperture.bottom[y]))
                    return false;
                return turned ? priorAt(x, y, v) : priorAt(y, x, v);
            });
        if ((aperture.active && light.sx > 0) || upright.active) {
            for (int band = 0; band < bands; band++) {
                // Eight rows, at most six measurements per row.
                std::array<float, 8 * 6> ratios;
                int n = 0, start = 0, rows = 0;
                for (int sample = 0; sample < (calibrated ? 8 : 7); ++sample) {
                    const int cross = calibrated ? (16 * band + sample * 2 + 1) * gray.cols / (16 * bands)
                                                 : band * 30 + 2 + sample * 4;
                    int firstX = -1;
                    for (int along = extent - 5; along >= extent * 35 / 64; along -= 4) {
                        if (firstX >= 0 && firstX - along > 20)
                            break;
                        const int x = calibrated ? cross : along, y = calibrated ? along : cross;
                        if (!calibrated && (y < aperture.top[x] || y > aperture.bottom[x]))
                            continue;
                        float prior;
                        if (!priorAt(x, y, prior))
                            continue;
                        if (firstX < 0) {
                            firstX = along;
                            start += along;
                            rows++;
                        }
                        const int raw = gray.ptr<uint8_t>(y)[x];
                        float val = corrected(x, y, raw);
                        if (shade.active)
                            val = shade.apply(x, y, val);
                        // Compare the same display transfer on both sides.
                        // Otherwise each exposure treats enhanced ink in
                        // the previous strip as an illumination change.
                        val = printLevel(val);
                        const int floor = calibrated ? 36 : 65;
                        if (val > floor && prior > floor && val < 242 && prior < 242 &&
                            std::abs(val - prior) < (calibrated ? .24f * val : 40.f))
                            ratios[n++] = (prior / val - 1.f) *
                                (enhancePrint ? .48f : 1.f);
                    }
                }
                if (n >= 13 && rows >= 4) {
                    std::nth_element(ratios.begin(), ratios.begin() + n / 2, ratios.begin() + n);
                    change[band] = bounded(ratios[n / 2], -.10f, .10f);
                    edge[band] = float(start) / rows;
                }
            }
            for (int j = 0; j < bands; j++) {
                if (!edge[j])
                    continue;
                const float diff =
                    (change[std::max(0, j - 1)] + 2 * change[j] + change[std::min(bands - 1, j + 1)]) * .25f;
                if (calibrated) {
                    const float span = std::max(24.f, extent - 1 - edge[j]) * (enhancePrint ? 1.5f : 1.f);
                    upright.slope[j] = -diff / span;
                    upright.correction[j] = diff - upright.slope[j] * edge[j];
                    continue;
                }
                for (int i = 0; i < 25; i++) {
                    float x =
                        (FieldLight::boundary(i, gray.cols) + FieldLight::boundary(i + 1, gray.cols)) * .5f;
                    float t = bounded((x - edge[j]) / std::max(24.f, extent - 1 - edge[j]), 0.f, 1.f);
                    auto &g = light.gain[j][i];
                    g = bounded(g * (1 + diff * (1 - t*t)), 1.f, 4.f);
                }
            }
        }
    }
    if (upright.active && !first)
        upright.bake(gray.rows);
    // Audit actual joins, not just the registration status. A torn row
    // produces opposite-polarity steps in different scan lines. A solid
    // vertical rule or a gradual exposure change should not qualify.
    unsigned checked = 0, rising = 0, falling = 0;
    const bool rectangle = calibrated || nativeUnderlay;
    const bool clipRows = aperture.active || rectangle;
    if (rectangle) {
        // The calibrated field is a whole rectangle. Walk its projected
        // edges so rows that miss the sensor never enter the pixel loop.
        const double endX = gray.cols - .5, endY = gray.rows - .5;
        outline = {map(h, -.5, -.5), map(h, endX, -.5), map(h, endX, endY),
                   map(h, -.5, endY), map(h, -.5, -.5)};
    }
    for (int ty = divide(y0); ty <= divide(y1); ++ty) {
        if (clipRows) {
            lo.fill(x1);
            hi.fill(x0);
            for (unsigned i = 1; i < (rectangle ? 5 : outline.size()); i++) {
                auto a = outline[i - 1], b = outline[i];
                if (a.y > b.y)
                    std::swap(a, b);
                if (b.y == a.y)
                    continue;
                const int begin = std::max(ty * T, int(std::ceil(a.y))),
                          end = std::min((ty + 1) * T - 1, int(std::floor(b.y)));
                if (begin > end)
                    continue;
                const double slope = (b.x - a.x) / (b.y - a.y);
                for (int y = begin; y <= end; y++) {
                    const double x = a.x + (y - a.y) * slope;
                    lo[y - ty * T] = std::min(lo[y - ty * T], x);
                    hi[y - ty * T] = std::max(hi[y - ty * T], x);
                }
            }
        }
        for (int tx = divide(x0); tx <= divide(x1); ++tx) {
            auto &t = *tiles_.at({tx, ty});
            // No allocations or compression after the first pixel is written.
            if (!t.hot.size())
                throw std::runtime_error("canvas_hot_reservation_lost");
            auto *g = reinterpret_cast<float *>(t.hot.bytes());
            auto *mask = t.hot.bytes() + N * 4;
            for (int y = std::max(y0, ty * T); y <= std::min(y1, (ty + 1) * T - 1); ++y) {
                int begin = std::max(x0, tx * T), end = std::min(x1, (tx + 1) * T - 1),
                    validBegin = end + 1, validEnd = begin - 1;
                if (clipRows) {
                    begin = std::max(begin, int(lo[y - ty * T]) - 2);
                    end = std::min(end, int(hi[y - ty * T]) + 2);
                    if (end < begin)
                        continue;
                }
                // Overlap already belongs to the earlier sheet. Skip its
                // whole prefix before evaluating projective coordinates.
                int seam = begin;
                if (underlay) {
                    const auto *row = mask + (y - ty * T) * T;
                    const auto *hole = static_cast<const uint8_t *>(
                        std::memchr(row + (begin - tx * T), 0, end - begin + 1));
                    // Provisional pixels stay valid for readers. Revisit
                    // them before the first true gap in the coverage mask.
                    if (nativeUnderlay || inset) {
                        const auto *start = row + (begin - tx * T);
                        const auto *covered = static_cast<const uint8_t *>(
                            std::memchr(start, inset ? leading : ContactCorner::provisional, hole ? hole - start : end - begin + 1));
                        if (covered)
                            hole = covered;
                    }
                    if (!hole)
                        continue;
                    seam = tx * T + int(hole - row);
                    // Only revisit a narrow strip of registered paper.
                    // Ignore very short advances to avoid repeated blending.
                    const bool blendPaper = contact.active || (compensateShade && !nativeUnderlay);
                    begin = blendPaper && end - seam >= 6 ?
                        std::max(begin, seam - (nativeUnderlay ? 7 : 16)) : seam;
                }
                double nx = inv(0, 0) * begin + inv(0, 1) * y + inv(0, 2),
                       ny = inv(1, 0) * begin + inv(1, 1) * y + inv(1, 2),
                       den = inv(2, 0) * begin + inv(2, 1) * y + inv(2, 2);
                for (int x = begin; x <= end;
                     ++x, nx += inv(0, 0), ny += inv(1, 0), den += inv(2, 0)) {
                    if (!std::isfinite(den) || std::abs(den) < 1e-12)
                        continue;
                    const int k = (y - ty * T) * T + x - tx * T;
                    // First observation owns the pixel, including black ink.
                    if (underlay && mask[k] == 255 && x >= seam)
                        continue;
                    double reciprocal = 1. / den, qx = nx * reciprocal, qy = ny * reciprocal;
                    if (qx < -.5 || qy < -.5 || qx >= gray.cols - .5 || qy >= gray.rows - .5)
                        continue;
                    double sx = bounded(qx, 0., double(gray.cols - 1)),
                           sy = bounded(qy, 0., double(gray.rows - 1));
                    if (aperture.active && (sx < PaperAperture::railEnd || sy < aperture.top[int(sx)] ||
                                            sy > aperture.bottom[int(sx)]))
                        continue;
                    if (rim.active) {
                        auto d = turned ? rim.shift(sx, sy) : rim.shift(sy, sx);
                        const double u = sx + (turned ? d.x : d.y);
                        const double v = sy + (turned ? d.y : d.x);
                        if (u >= 0 && u <= gray.cols - 1 && v >= 0 && v <= gray.rows - 1 &&
                            (!aperture.active || (u >= PaperAperture::railEnd && v >= aperture.top[int(u)] &&
                                                  v <= aperture.bottom[int(u)]))) {
                            sx = u;
                            sy = v;
                        }
                    }
                    const bool outer = inset && sx >= gray.cols - inset;
                    const bool pendingEdge = revisit && outer && washed[int(sy) * 24 / gray.rows];
                    if (outer && mask[k] && x >= seam)
                        continue;
                    int ix = int(sx), iy = int(sy), jx = std::min(ix + 1, gray.cols - 1),
                        jy = std::min(iy + 1, gray.rows - 1);
                    float ax = float(sx - ix), ay = float(sy - iy);
                    const auto *a = gray.ptr<std::uint8_t>(iy);
                    const auto *b = gray.ptr<std::uint8_t>(jy);
                    float v = (a[ix] * (1 - ax) + a[jx] * ax) * (1 - ay) +
                              (b[ix] * (1 - ax) + b[jx] * ax) * ay;
                    v = corrected(sx, sy, v);
                    if (shade.active)
                        v = shade.apply(sx, sy, v);
                    // Recover contrast in pale print after the optical and
                    // seam corrections. Keep black, paper and highlights fixed.
                    v = printLevel(v);
                    if (underlay) {
                        if (x < seam) {
                            // Keep dark strokes and disagreement entirely
                            // with the original owner. Fade exposure only.
                            if (nativeUnderlay) {
                                if (std::min(v, g[k]) > 150 && std::abs(v - g[k]) < 28)
                                    g[k] += (v - g[k]) * ((8 + x - seam) * .125f);
                            } else if (std::min(v, g[k]) > 52 && std::abs(v - g[k]) < 32) {
                                // Only blend flat exposure, never a displaced ink edge.
                                const float gradient = std::max(std::abs(int(a[jx]) - a[ix]),
                                                                std::abs(int(b[ix]) - a[ix]));
                                if (gradient < 9 && x > tx * T && mask[k - 1] &&
                                    std::abs(g[k] - g[k - 1]) < 12) {
                                    const float t = (17 + x - seam) / 17.f;
                                    g[k] += (v - g[k]) * (t * t * (3 - 2 * t));
                                }
                            }
                            continue;
                        }
                        if (x == seam && !mask[k] && x >= tx*T+2 && mask[k-1] && mask[k-2]) {
                            ++checked;
                            const float jump = v - g[k-1];
                            if (std::abs(jump) > 64 && std::abs(g[k-1]-g[k-2]) < 18 &&
                                std::abs(int(a[ix])-a[jx]) < 16 && std::abs(int(a[ix])-b[ix]) < 16) {
                                // A real printed edge can coincide exactly with
                                // the ownership boundary. Count only if the new
                                // exposure disagrees *inside* the overlap too.
                                if ((turned ? iy : ix) >= 3) {
                                    const int prior = turned ? gray.ptr<uint8_t>(iy-3)[ix] : a[ix-3];
                                    if (std::abs(prior-int(a[ix])) < 18) {
                                        rising += jump > 0;
                                        falling += jump < 0;
                                    }
                                }
                            }
                        }
                        const bool obscured = corner.covers(sx, sy);
                        // A successive penumbra can still be a better
                        // observation than a fully clipped corner.
                        if (mask[k] && obscured && (g[k] > 20 || v <= 20))
                            continue;
                        if (mask[k] == leading && v >= g[k] - 24) {
                            mask[k] = 255;
                            continue;
                        }
                        g[k] = v;
                        mask[k] = pendingEdge && v >= 145 ? leading : obscured ? ContactCorner::provisional : 255;
                        validBegin = std::min(validBegin, x);
                        validEnd = x;
                        continue;
                    }
                    // rawToWork is affine. Avoid a second projective division
                    // and general matrix product at every output pixel.
                    double smallX = toSmall(0, 0) * qx + toSmall(0, 1) * qy + toSmall(0, 2),
                           smallY = toSmall(1, 0) * qx + toSmall(1, 1) * qy + toSmall(1, 2);
                    float alpha = first ? 1.f : bounded(float((smallX - 32.) / 7.), 0.f, 1.f);
                    if (smallX < 0 || smallX >= 159 || smallY < 0 || smallY >= 287)
                        alpha = 0;
                    if (!mask[k]) {
                        g[k] = v;
                        mask[k] = 255;
                    } else
                        g[k] = g[k] * (1 - alpha) + v * alpha;
                    validBegin = std::min(validBegin, x);
                    validEnd = x;
                }
                if (validBegin <= validEnd) {
                    if (!bounds_.width)
                        bounds_ = {validBegin, y, validEnd - validBegin + 1, 1};
                    else {
                        int bx = std::min(bounds_.x, validBegin), by = std::min(bounds_.y, y),
                            ex = std::max(bounds_.x + bounds_.width, validEnd + 1),
                            ey = std::max(bounds_.y + bounds_.height, y + 1);
                        bounds_ = {bx, by, ex - bx, ey - by};
                    }
                }
            }
        }
    }
    if (!first && checked >= 80 && std::min(rising,falling) >= 5 &&
        (rising+falling)*10 >= checked && std::min(rising,falling)*40 >= checked)
        ++suspectSeams_;
    return true;
}
// The union of rotated frames has a sawtooth silhouette. Build an inward
// envelope only after sealing. The live mask still owns the exact measured
// support, including gaps; smoothing can never extend it onto unseen paper.
void MemoryCanvas::finishEdges() noexcept {
    const int width = bounds_.width;
    if (width < 96 || bounds_.height < 96 || edges_.size())
        return;
    try {
        edges_.allocate(size_t(width) * sizeof(Column), budget_, budget_->canvas);
    } catch (const std::bad_alloc &) {
        return; // Optional finishing pass. The untrimmed result is still valid.
    }
    auto *columns = reinterpret_cast<Column *>(edges_.bytes());
    for (int x = 0; x < width; ++x)
        new (&columns[x]) Column{};
    constexpr int margin = 32;
    // Tiles are ordered by column then row. Traverse from the outside
    // on each side, continuing the paper check across 128-row boundaries.
    auto visit = [&](auto &entry, int side, bool inspectInk) {
        const int left = entry.first.first * T - bounds_.x;
        const int top = entry.first.second * T;
        auto &t = *entry.second;
        const auto *p = t.hot.bytes();
        if (!p) {
            unpack(t.cold.bytes(), t.coldSize, scratch_.data());
            p = scratch_.data();
        }
        const auto *mask = p + N * 4;
        for (int x = std::max(0, -left); x < std::min(T, width - left); ++x) {
            auto &column = columns[left + x];
            auto &edge = side > 0 ? column.top : column.bottom;
            const int limit = side > 0 ? T : -1;
            int y = side > 0 ? 0 : T - 1;
            if (!inspectInk) {
                if (edge.start != INT_MAX)
                    continue;
                while (y != limit && !mask[y * T + x])
                    y += side;
                if (y == limit)
                    continue;
                edge.start = side * (top + y);
                edge.inset = edge.start;
                continue;
            }
            if (edge.start == INT_MAX || edge.count >= margin + 2)
                continue;
            y = side * (edge.start + edge.count) - top;
            if (y < 0 || y >= T)
                continue;
            for (; edge.count < margin + 2 && y != limit; y += side) {
                if (!mask[y * T + x]) {
                    ++edge.count;
                    continue;
                }
                float value;
                std::memcpy(&value, p + (y * T + x) * 4, 4);
                edge.low = std::min(edge.low, uint8_t(value));
                edge.high = std::max(edge.high, uint8_t(value));
                // Protect narrow rules and glyphs that start right at
                // the boundary, including strokes parallel to the column.
                if (edge.low < 16 || edge.high - edge.low > std::max(19, edge.high / 3))
                    break;
                // A single brighter neighbour may be a neighbouring
                // exposure strip. Require paper on both sides of a rule.
                const int k = y * T + x;
                if (x >= 5 && x + 5 < T && mask[k - 5] && mask[k + 5]) {
                    float a, b;
                    std::memcpy(&a, p + (k - 5) * 4, 4);
                    std::memcpy(&b, p + (k + 5) * 4, 4);
                    const float paper = std::min(a, b);
                    if (paper - value > std::max(19.f, .25f * paper))
                        break;
                }
                ++edge.count;
            }
            edge.safe = edge.start + std::max(0, edge.count - 2);
        }
    };
    bool trimmed = false;
    for (bool upper : {true, false}) {
        auto scan = [&](bool ink) {
            if (upper) {
                for (auto &entry : tiles_)
                    visit(entry, 1, ink);
            } else {
                for (auto it = tiles_.rbegin(); it != tiles_.rend(); ++it)
                    visit(*it, -1, ink);
            }
        };
        scan(false);
        auto edge = [&](int i) -> Border & { return upper ? columns[i].top : columns[i].bottom; };
        int steps = 0;
        for (int i = width / 10 + 1; i < width - width / 10; ++i)
            if (edge(i).start != INT_MAX && edge(i - 1).start != INT_MAX &&
                std::abs(edge(i).start - edge(i - 1).start) >= 3)
                ++steps;
        if (!steps)
            continue;
        trimmed = true;
        scan(true);
        // Two linear sweeps give a slope-limited inner contour. Never
        // propagate a tapered end or a disconnected strip across a gap.
        for (int direction : {1, -1}) {
            float level = -1e8f;
            for (int j = 0; j < width; ++j) {
                auto &b = edge(direction > 0 ? j : width - 1 - j);
                if (b.start == INT_MAX) {
                    level = -1e8f;
                    continue;
                }
                level = bounded(level - .12f, float(b.start), float(b.start + margin));
                b.inset = std::max(b.inset, int(std::lround(level)));
            }
        }
        // Round the crests of the envelope without cutting more than the
        // verified paper margin. Neighbourhoods terminate at empty columns.
        for (int i = 0; i < width; ++i) {
            auto &b = edge(i);
            if (b.start == INT_MAX)
                continue;
            int sum = b.inset - b.start, n = 1;
            for (int dir : {-1, 1}) {
                for (int k = 1; k <= margin; ++k) {
                    const int j = i + dir * k;
                    if (j < 0 || j >= width || edge(j).start == INT_MAX ||
                        std::abs(edge(j).inset - b.inset) >= margin)
                        break;
                    sum += edge(j).inset - b.start;
                    ++n;
                }
            }
            b.count = uint8_t(bounded((sum + n / 2) / n + 2, 0, margin));
        }
        for (int i = 0; i < width; ++i)
            if (edge(i).start != INT_MAX)
                edge(i).inset = edge(i).start + edge(i).count;
        // A column protected by a glyph also protects its neighbours.
        // A forward/backward minimum avoids isolated uncut spikes.
        for (int direction : {1, -1}) {
            float limit = 1e8f;
            for (int j = 0; j < width; ++j) {
                auto &b = edge(direction > 0 ? j : width - 1 - j);
                if (b.start == INT_MAX) {
                    limit = 1e8f;
                    continue;
                }
                limit = std::min(float(b.safe), limit + .35f);
                b.inset = std::max(b.start, std::min(int(limit), b.inset));
            }
        }
    }
    if (!trimmed)
        edges_.clear();
}

void MemoryCanvas::compact() noexcept {
    // The existing representation is retained if optional compaction cannot
    // acquire replacement pages. Never change already accepted pixels.
    for (auto &entry : tiles_) {
        auto &t = *entry.second;
        if (!t.hot.size()) continue;
        try { compress(t); } catch (...) { /* Keep the original hot tile. */ }
    }
}
Code MemoryCanvas::row(int row, std::uint8_t *gray, std::uint8_t *mask, std::size_t capacity) {
    if (row < 0 || row >= bounds_.height || !gray || !mask || capacity < std::size_t(bounds_.width))
        return Code::InvalidArgument;
    std::memset(gray, 255, bounds_.width);
    std::memset(mask, 0, bounds_.width);
    int y = row + bounds_.y, ty = divide(y);
    for (int tx = divide(bounds_.x); tx <= divide(bounds_.x + bounds_.width - 1); ++tx) {
        auto it = tiles_.find({tx, ty});
        if (it == tiles_.end())
            continue;
        auto &t = *it->second;
        const std::uint8_t *p = t.hot.bytes();
        if (!p) {
            unpackRow(t.cold.bytes(), t.coldSize, y - ty * T, scratch_.data());
            p = scratch_.data();
        }
        auto *values = reinterpret_cast<const float *>(p);
        auto *valid = p + N * 4;
        for (int x = std::max(bounds_.x, tx * T);
             x < std::min(bounds_.x + bounds_.width, (tx + 1) * T); ++x) {
            int k = (y - ty * T) * T + x - tx * T, j = x - bounds_.x;
            if (valid[k] && visible(x, y)) {
                mask[j] = 255;
                gray[j] = std::uint8_t(bounded(values[k] + .5f, 0.f, 255.f));
            }
        }
    }
    return Code::Ok;
}
Code MemoryCanvas::preview(int w, int h, std::uint8_t *gray, std::uint8_t *mask,
                           std::size_t capacity) {
    if (w < 1 || h < 1 || w > 1024 || h > 256 || !gray || !mask || capacity < std::size_t(w) * h)
        return Code::InvalidArgument;
    if (!bounds_.width)
        return Code::NotReady;
    // The same horizontal map is used by every preview row.
    std::array<int, 1024> columns;
    for (int x = 0; x < w; ++x)
        columns[x] = bounds_.x + std::min(bounds_.width - 1, int((double(x) + .5) * bounds_.width / w));
    for (int y = 0; y < h; ++y) {
        int wy =
            bounds_.y + std::min(bounds_.height - 1, int((double(y) + .5) * bounds_.height / h));
        std::pair<int, int> last{std::numeric_limits<int>::min(), 0};
        const std::uint8_t *p = nullptr;
        for (int x = 0; x < w; ++x) {
            const int wx = columns[x];
            auto key = std::make_pair(divide(wx), divide(wy));
            if (key != last) {
                last = key;
                auto it = tiles_.find(key);
                p = nullptr;
                if (it != tiles_.end()) {
                    auto &t = *it->second;
                    p = t.hot.bytes();
                    if (!p) {
                        unpackRow(t.cold.bytes(), t.coldSize, wy - key.second * T, scratch_.data());
                        p = scratch_.data();
                    }
                }
            }
            unsigned k = (wy - key.second * T) * T + wx - key.first * T;
            std::size_t out = std::size_t(y) * w + x;
            mask[out] = p && visible(wx, wy) && p[N * 4 + k] ? 255 : 0;
            if (mask[out]) {
                float v;
                std::memcpy(&v, p + k * 4, 4);
                gray[out] = std::uint8_t(bounded(v + .5f, 0.f, 255.f));
            } else
                gray[out] = 255;
        }
    }
    return Code::Ok;
}
} // namespace pen::stream
