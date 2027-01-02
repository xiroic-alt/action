#include "sensor_controls.hpp"
#include <cassert>
#include <map>
#include <vector>
using namespace penchat_scan;
struct Sensor {
  std::map<unsigned,int> values{{V4L2_CID_EXPOSURE,74},{V4L2_CID_ANALOGUE_GAIN,45}};
  bool queryFail=false,readFail=false,writeFail=false,ignoreWrite=false;
  unsigned flags=0; int step=1;
  std::vector<unsigned> writes;
  int operator()(unsigned long request,void *p) {
    if (request==VIDIOC_QUERYCTRL) {
      if (queryFail)return -1;
      auto &q=*static_cast<v4l2_queryctrl *>(p);
      q.type=V4L2_CTRL_TYPE_INTEGER; q.minimum=1; q.maximum=679;
      q.step=step; q.flags=flags; return 0;
    }
    auto &c=*static_cast<v4l2_control *>(p);
    if (request==VIDIOC_G_CTRL) {if(readFail)return -1;c.value=values.at(c.id);return 0;}
    assert(request==VIDIOC_S_CTRL); writes.push_back(c.id);
    if(writeFail)return -1;
    if(!ignoreWrite)values.at(c.id)=c.value;
    return 0;
  }
};
template<class F> void rejects(F f){bool threw=false;try{f();}catch(const std::runtime_error &){threw=true;}assert(threw);}
int main() {
  Sensor s;
  const int originalExposure=sensorControl(s,V4L2_CID_EXPOSURE);
  const int originalGain=sensorControl(s,V4L2_CID_ANALOGUE_GAIN);
  setSensorControl(s,V4L2_CID_EXPOSURE,22);
  setSensorControl(s,V4L2_CID_ANALOGUE_GAIN,30);
  assert(s.values.at(V4L2_CID_EXPOSURE)==22&&s.values.at(V4L2_CID_ANALOGUE_GAIN)==30);
  // A partial initialization is recoverable using the acknowledged snapshot.
  s.writeFail=true;rejects([&]{setSensorControl(s,V4L2_CID_ANALOGUE_GAIN,31);});s.writeFail=false;
  setSensorControl(s,V4L2_CID_EXPOSURE,originalExposure);
  setSensorControl(s,V4L2_CID_ANALOGUE_GAIN,originalGain);
  assert(s.values.at(V4L2_CID_EXPOSURE)==74&&s.values.at(V4L2_CID_ANALOGUE_GAIN)==45);
  const auto writes=s.writes.size();
  rejects([&]{setSensorControl(s,V4L2_CID_EXPOSURE,0);});
  rejects([&]{setSensorControl(s,V4L2_CID_EXPOSURE,680);});
  for (unsigned flag:{V4L2_CTRL_FLAG_DISABLED,V4L2_CTRL_FLAG_READ_ONLY,V4L2_CTRL_FLAG_INACTIVE}) {
    s.flags=flag;rejects([&]{setSensorControl(s,V4L2_CID_EXPOSURE,22);});
  }
  s.flags=0;s.step=2;rejects([&]{setSensorControl(s,V4L2_CID_EXPOSURE,22);});
  s.step=0;rejects([&]{setSensorControl(s,V4L2_CID_EXPOSURE,22);});s.step=1;
  s.queryFail=true;rejects([&]{setSensorControl(s,V4L2_CID_EXPOSURE,22);});s.queryFail=false;
  assert(s.writes.size()==writes);
  s.ignoreWrite=true;rejects([&]{setSensorControl(s,V4L2_CID_EXPOSURE,22);});s.ignoreWrite=false;
  s.readFail=true;rejects([&]{sensorControl(s,V4L2_CID_EXPOSURE);});
}
