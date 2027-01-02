#include "isp_geometry.hpp"
#include <cassert>
#include <climits>
using namespace penchat_scan;
struct Isp {
  v4l2_rect bounds{0,0,640,480},crop{72,112,480,240};
  unsigned width=640,height=480,writes=0;
  bool unavailable=false,writeError=false,clamp=false,lateClamp=false,changedFormat=false;
  int operator()(unsigned long request,void *value) {
    if(request==VIDIOC_G_FMT) {
      auto &f=*static_cast<v4l2_format *>(value);assert(f.type==V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE);
      f.fmt.pix_mp.width=changedFormat?320:width;f.fmt.pix_mp.height=height;
      f.fmt.pix_mp.num_planes=1;f.fmt.pix_mp.pixelformat=V4L2_PIX_FMT_NV12;return 0;
    }
    auto &s=*static_cast<v4l2_selection *>(value);assert(s.type==V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE);
    if(request==VIDIOC_G_SELECTION) {
      if(unavailable)return -1;
      s.r=s.target==V4L2_SEL_TGT_CROP_BOUNDS?bounds:crop;return 0;
    }
    assert(request==VIDIOC_S_SELECTION && s.target==V4L2_SEL_TGT_CROP);++writes;
    if(writeError)return -1;
    crop=s.r;if(clamp)crop.width-=2;
    s.r=crop;if(lateClamp)crop.height-=2;return 0;
  }
};
template<class F>void rejects(F f){bool failed=false;try{f();}catch(const std::runtime_error &){failed=true;}assert(failed);}
int main() {
  Isp i;const auto original=ispRect(i,V4L2_SEL_TGT_CROP);
  // A square in source coordinates previously had unequal horizontal/vertical
  // pixel scales. Native selection must remove that before any pixels arrive.
  assert(std::uint64_t(i.width)*i.crop.height!=std::uint64_t(i.height)*i.crop.width);
  configureNativeIsp(i,640,480);assert(sameIspRect(i.crop,i.bounds));
  assert(i.width==i.crop.width&&i.height==i.crop.height);
  setIspCrop(i,original);assert(sameIspRect(i.crop,original));
  Isp offset;offset.bounds={8,4,640,480};configureNativeIsp(offset,640,480);
  assert(sameIspRect(offset.crop,offset.bounds)); // No assumed sensor origin.
  Isp unavailable;unavailable.unavailable=true;rejects([&]{configureNativeIsp(unavailable,640,480);});assert(!unavailable.writes);
  Isp wrong;wrong.bounds.width=800;rejects([&]{configureNativeIsp(wrong,640,480);});assert(!wrong.writes);
  Isp odd;odd.bounds.left=1;rejects([&]{configureNativeIsp(odd,640,480);});assert(!odd.writes);
  Isp bad;bad.writeError=true;rejects([&]{configureNativeIsp(bad,640,480);});
  Isp adjusted;adjusted.clamp=true;rejects([&]{configureNativeIsp(adjusted,640,480);});
  adjusted.clamp=false;setIspCrop(adjusted,original);assert(sameIspRect(adjusted.crop,original));
  Isp late;late.lateClamp=true;rejects([&]{configureNativeIsp(late,640,480);});
  Isp fmt;fmt.changedFormat=true;rejects([&]{configureNativeIsp(fmt,640,480);});
  const unsigned writes=i.writes;
  rejects([&]{setIspCrop(i,v4l2_rect{-2,0,640,480});});
  rejects([&]{setIspCrop(i,v4l2_rect{0,0,642,480});});
  rejects([&]{setIspCrop(i,v4l2_rect{0,0,640,479});});
  assert(i.writes==writes);
  assert(!validIspRect(v4l2_rect{INT_MAX-1,0,4,480}));
}
