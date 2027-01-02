#pragma once
#include "profile.hpp"
#include <cstdint>
#include <algorithm>

namespace penchat_scan {
struct IspSourceCrop {
  std::string card;
  SensorRegion bounds,crop;
};
inline CaptureProfile resolvePaperRegion(CaptureProfile p,const std::vector<IspSourceCrop> &sources) {
  if(p.regionSource==OpticalRegionSource::Fixed)return p;
  bool found=false;
  SensorRegion nativeBounds;
  for(const auto &source:sources) {
    if(source.card!="rkisp_mainpath")continue;
    if(found)throw std::runtime_error("ambiguous system paper crop");
    found=true;
    const auto &b=source.bounds;const auto &r=source.crop;
    nativeBounds=b;
    if(b.left<0 || b.top<0 || b.width!=p.width || b.height!=p.height ||
        r.left<b.left || r.top<b.top || r.width<2 || r.height<2 ||
        std::int64_t(r.left)+r.width>std::int64_t(b.left)+b.width ||
        std::int64_t(r.top)+r.height>std::int64_t(b.top)+b.height)
      throw std::runtime_error("invalid system paper crop");
    p.opticalRegion={r.left-b.left,r.top-b.top,r.width,r.height};
    const auto paper=sensorRegion(p);
    if(paper.left==0 && paper.top==0 && paper.width==p.width && paper.height==p.height)
      throw std::runtime_error("system paper crop is not calibrated");
  }
  if(!found)throw std::runtime_error("system paper crop missing");
  for(const auto &source:sources) {
    const auto &b=source.bounds;
    if(b.left!=nativeBounds.left || b.top!=nativeBounds.top ||
        b.width!=nativeBounds.width || b.height!=nativeBounds.height)
      throw std::runtime_error("inconsistent ISP source coordinate spaces");
  }
  p.calibratedPaperRegion=p.opticalRegion;
  if(p.optics.wholePaper)p.opticalRegion={};
  validateProfile(p);return p;
}
} // namespace penchat_scan
