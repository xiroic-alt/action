#include "paper_region.hpp"
#include "capture_stream.hpp"
#include "optical_config.hpp"
#include <cassert>
#include <climits>
#include <algorithm>
using namespace penchat_scan;
template<class F>void rejects(F f){bool failed=false;try{f();}catch(const std::runtime_error &){failed=true;}assert(failed);}
int main() {
  const auto enabled=scanProfileById("cherry-sc031gs");
  auto base=enabled;base.optics.wholePaper=false;
  std::vector<IspSourceCrop> sources{{"rkisp_selfpath",{0,0,640,480},{72,112,480,240}},
      {"rkisp_mainpath",{0,0,640,480},{56,64,584,336}}};
  const auto p=resolvePaperRegion(base,sources);const auto r=sensorRegion(p);
  assert(r.left==56&&r.top==64&&r.width==584&&r.height==336);
  auto config=opticalConfig(p,"");assert(config.width==584&&config.height==336);
  assert(config.calibration->sensorWidth==584&&config.calibration->sensorHeight==336);
  std::vector<uint8_t> pixels(640*480,41);
  for(int y=r.top;y<r.top+r.height;++y)
    std::fill_n(pixels.data()+size_t(y)*640+r.left,r.width,210);
  pixels[200*640+300]=16; // Genuine dark text inside the paper must remain.
  FrameView input{pixels.data(),pixels.size(),640,480,640,123,456};
  const auto paper=paperFrame(input,p);
  assert(paper.y==pixels.data()+64*640+56&&paper.stride==640&&paper.width==584&&paper.height==336);
  assert(paper.y[0]==210&&paper.y[335*640+583]==210);
  assert(paper.y[(200-64)*640+300-56]==16);
  assert(pixels[0]==41&&pixels[479*640]==41); // Housing excluded by view, not recolored/copied.
  assert(paper.sequence==123&&paper.timestamp==456);
  auto offset=sources;for(auto &source:offset) {
    source.bounds.left=8;source.bounds.top=4;source.crop.left+=8;source.crop.top+=4;
  }
  const auto same=resolvePaperRegion(base,offset);assert(sensorRegion(same).left==56&&sensorRegion(same).top==64);
  rejects([&]{resolvePaperRegion(base,{});});
  auto duplicate=sources;duplicate.push_back(sources[1]);rejects([&]{resolvePaperRegion(base,duplicate);});
  auto invalid=sources;invalid[1].crop={0,0,640,480};rejects([&]{resolvePaperRegion(base,invalid);});
  invalid=sources;invalid[1].crop.left=-1;rejects([&]{resolvePaperRegion(base,invalid);});
  invalid=sources;invalid[1].crop.width=INT_MAX;rejects([&]{resolvePaperRegion(base,invalid);});
  invalid=sources;invalid[1].bounds.width=800;rejects([&]{resolvePaperRegion(base,invalid);});
  invalid=sources;invalid[0].bounds.left=8;rejects([&]{resolvePaperRegion(base,invalid);});
  auto fixed=scanProfileById("s6-pag7920");
  assert(sensorRegion(resolvePaperRegion(fixed,sources)).left==sensorRegion(fixed).left);
  const auto fitted=resolvePaperRegion(enabled,sources);const auto field=sensorRegion(fitted);
  const auto full=opticalConfig(fitted,"");
  assert(full.width==640 && full.height==480);
  assert(full.wholePaper && !full.networkWidth && !full.networkHeight);
  assert(field.left==0 && field.top==0 && field.width==640 && field.height==480);
  assert(fitted.calibratedPaperRegion.left==56 && fitted.calibratedPaperRegion.width==584);
  const auto view=paperFrame(input,fitted);
  assert(view.y==pixels.data() && view.width==640 && view.height==480);
  assert(view.y[200*640+300]==16);
}
