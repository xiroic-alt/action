#pragma once
#include <linux/videodev2.h>
#include <stdexcept>

namespace penchat_scan {
// Driver control units, not milliseconds/ISO. All access stays with the capture
// lease owner; this helper never opens devices or changes timing/blanking.
template<class Io>
int sensorControl(Io &&io, unsigned id) {
  v4l2_control c{}; c.id=id;
  if (io(VIDIOC_G_CTRL,&c)<0)
    throw std::runtime_error("cannot read scan sensor control");
  return c.value;
}
template<class Io>
void setSensorControl(Io &&io, unsigned id, int value) {
  v4l2_queryctrl q{}; q.id=id;
  if (io(VIDIOC_QUERYCTRL,&q)<0 || q.type!=V4L2_CTRL_TYPE_INTEGER ||
      (q.flags&(V4L2_CTRL_FLAG_DISABLED|V4L2_CTRL_FLAG_READ_ONLY|V4L2_CTRL_FLAG_INACTIVE)) ||
      q.step<1 || value<q.minimum || value>q.maximum ||
      (static_cast<long long>(value)-q.minimum)%q.step)
    throw std::runtime_error("unsupported scan sensor control range");
  v4l2_control c{}; c.id=id; c.value=value;
  if (io(VIDIOC_S_CTRL,&c)<0 || sensorControl(io,id)!=value)
    throw std::runtime_error("scan sensor control not applied");
}
} // namespace penchat_scan
