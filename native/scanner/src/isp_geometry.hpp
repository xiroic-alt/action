#pragma once
#include <linux/videodev2.h>
#include <cstdint>
#include <stdexcept>
#include <string>

namespace penchat_scan {
inline bool sameIspRect(const v4l2_rect &a,const v4l2_rect &b) {
  return a.left==b.left && a.top==b.top && a.width==b.width && a.height==b.height;
}
inline bool validIspRect(const v4l2_rect &r) {
  return r.left>=0 && r.top>=0 && r.width>=2 && r.height>=2 &&
      !(r.left&1) && !(r.top&1) && !(r.width&1) && !(r.height&1) &&
      std::uint64_t(r.left)+r.width<=INT32_MAX && std::uint64_t(r.top)+r.height<=INT32_MAX;
}
inline bool insideIspRect(const v4l2_rect &r,const v4l2_rect &bounds) {
  return validIspRect(r) && validIspRect(bounds) && r.left>=bounds.left && r.top>=bounds.top &&
      std::uint64_t(r.left)+r.width<=std::uint64_t(bounds.left)+bounds.width &&
      std::uint64_t(r.top)+r.height<=std::uint64_t(bounds.top)+bounds.height;
}
template<class Io>
v4l2_rect ispRect(Io &&io,unsigned target) {
  v4l2_selection s{};s.type=V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;s.target=target;
  if(io(VIDIOC_G_SELECTION,&s)<0 || !validIspRect(s.r))
    throw std::runtime_error("scan ISP selection unavailable or invalid");
  return s.r;
}
template<class Io>
void setIspCrop(Io &&io,const v4l2_rect &crop) {
  const auto bounds=ispRect(io,V4L2_SEL_TGT_CROP_BOUNDS);
  if(!insideIspRect(crop,bounds))throw std::runtime_error("scan ISP crop outside source bounds");
  v4l2_selection s{};s.type=V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;s.target=V4L2_SEL_TGT_CROP;s.r=crop;
  if(io(VIDIOC_S_SELECTION,&s)<0 || !sameIspRect(s.r,crop) ||
      !sameIspRect(ispRect(io,V4L2_SEL_TGT_CROP),crop))
    throw std::runtime_error("scan ISP crop was rejected or adjusted");
}
template<class Io>
void configureNativeIsp(Io &&io,unsigned width,unsigned height) {
  const auto bounds=ispRect(io,V4L2_SEL_TGT_CROP_BOUNDS);
  if(bounds.width!=width || bounds.height!=height)
    throw std::runtime_error("scan ISP native source does not match capture dimensions");
  setIspCrop(io,bounds);
  v4l2_format f{};f.type=V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
  if(io(VIDIOC_G_FMT,&f)<0 || f.fmt.pix_mp.width!=width || f.fmt.pix_mp.height!=height ||
      f.fmt.pix_mp.pixelformat!=V4L2_PIX_FMT_NV12 || f.fmt.pix_mp.num_planes!=1)
    throw std::runtime_error("scan ISP output changed after native crop");
}
} // namespace penchat_scan
