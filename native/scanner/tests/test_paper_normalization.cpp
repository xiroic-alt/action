#include "pen_stream/dark_paper.hpp"
#include <cassert>
using namespace penchat_scan;
int main() {
  PaperHistogram paper;for(unsigned i=0;i<1024;++i)paper.add(i%4?64:16);
  auto tone=DarkPaperTone::estimateDimWhite(paper);
  assert(tone.paper==64&&tone.target==220);
  auto previous=tone;tone.stabilizeDimWhite(previous);assert(tone.target==220);
  uint8_t source[256],out[256];for(unsigned i=0;i<256;++i)source[i]=uint8_t(i);
  tone.apply(source,out,256);assert(out[0]==0&&out[16]==55&&out[64]==220&&out[255]==250);
  for(unsigned i=1;i<256;++i)assert(out[i]>=out[i-1]);
  assert(out[128]<out[200]&&out[200]<out[255]); // Highlight detail is rolled off, not flattened.
  tone.apply(source,source,256);for(unsigned i=0;i<256;++i)assert(source[i]==out[i]);
  for(unsigned value:{0u,4u,64u,255u}) {
    PaperHistogram flat;for(unsigned i=0;i<256;++i)flat.add(uint8_t(value));
    assert(!DarkPaperTone::estimateDimWhite(flat).enabled());
  }
  PaperHistogram dim;for(unsigned i=0;i<256;++i)dim.add(i%4?20:0);
  auto capped=DarkPaperTone::estimateDimWhite(dim);assert(capped.target==80);
  PaperHistogram bright;for(unsigned i=0;i<256;++i)bright.add(i%4?220:24);
  assert(!DarkPaperTone::estimateDimWhite(bright).enabled());
  PaperHistogram almost;for(unsigned i=0;i<256;++i)almost.add(i%4?219:24);
  auto fade=DarkPaperTone::estimateDimWhite(almost);assert(fade.target==220);
  DarkPaperTone old{74,160};old.stabilize(DarkPaperTone{68,136});assert(old.target==157);
}
