#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace penchat_scan {
struct PaperHistogram {
  std::array<unsigned, 256> bins{};
  unsigned count = 0;

  void add(uint8_t pixel) {
    ++bins[pixel];
    ++count;
  }

  int percentile(unsigned percent) const {
    if (!count) return 0;
    const auto limit = (uint64_t(count) * percent + 99) / 100;
    unsigned cumulative = 0;
    for (unsigned i = 0; i < bins.size(); ++i) {
      cumulative += bins[i];
      if (cumulative >= limit) return int(i);
    }
    return 255;
  }
};

struct DarkPaperTone {
  int paper = 0, target = 0;

  bool enabled() const { return target > paper; }

  static DarkPaperTone estimate(const PaperHistogram &hist) {
    DarkPaperTone tone;
    // A hot spot from the pen lamp can fill the top few percent of
    // the histogram. Use the bulk paper instead of that bright tail.
    tone.paper = hist.percentile(80);
    const int span = tone.paper - hist.percentile(10);
    // Leave normal and nearly featureless/clipped images alone. Fade out
    // correction as the paper approaches 120, and cap lift at four times.
    if (hist.count < 128 || span < 10 || tone.paper >= 120) return tone;
    tone.target = std::min({160, 240 - tone.paper, 4 * tone.paper});
    return tone;
  }

  static DarkPaperTone estimateDimWhite(const PaperHistogram &hist) {
    DarkPaperTone tone;
    tone.paper=hist.percentile(80);
    // A white sheet captured conservatively can be much darker than the
    // legacy paper mask. Keep unlit/flat/clipped inputs out, retain the black
    // point and bound amplification; highlights use the same roll-off below.
    if(hist.count<128 || tone.paper<8 || tone.paper>=220 ||
        tone.paper-hist.percentile(10)<10)return tone;
    tone.target=std::min(220,4*tone.paper);
    return tone;
  }

  void stabilize(const DarkPaperTone &previous) {
    stabilizeWithin(previous,std::min(160,240-paper));
  }

  void stabilizeDimWhite(const DarkPaperTone &previous) {
    stabilizeWithin(previous,220);
  }

  void stabilizeWithin(const DarkPaperTone &previous,int ceiling) {
    // Only average neighboring estimates of similar brightness. A bright,
    // clipped or unlit frame breaks the sequence instead of inheriting gain.
    if (!enabled() || !previous.enabled() ||
        std::abs(paper - previous.paper) > std::max(2, paper / 10)) return;
    const int priorTarget = (paper * previous.target + previous.paper / 2) / previous.paper;
    target = std::min({ceiling, 4 * paper, (3 * target + priorTarget + 2) / 4});
  }

  std::array<uint8_t,256> lookupTable() const {
    std::array<uint8_t, 256> table;
    for (int i = 0; i < int(table.size()); ++i) {
      if(!enabled()){table[i]=uint8_t(i);continue;}
      // Keep the black point fixed and compress the highlights above the
      // estimated paper level instead of flattening them at the white limit.
      const int value = i <= paper
        ? (i * target + paper / 2) / paper
        : target + ((i - paper) * (250 - target) + (255 - paper) / 2) / (255 - paper);
      table[i] = uint8_t(value);
    }
    return table;
  }

  void apply(const uint8_t *source, uint8_t *output, size_t size) const {
    const auto table=lookupTable();
    for (size_t i = 0; i < size; ++i)
      output[i] = table[source[i]];
  }
};
}
