#include "hardware.hpp"
#ifdef PENCHAT_CVI_CAPTURE
#include "cvi_capture.hpp"
#endif
#include "capture_timing.hpp"
#include <time.h>
#include "board_config.hpp"
#include "start_policy.hpp"
#include "file_read.hpp"
#include "hardware_ops.hpp"
#include "sensor_controls.hpp"
#include "isp_geometry.hpp"
#include "paper_region.hpp"
#include "app_identity.hpp"
#include <algorithm>
#include <chrono>
#include <csignal>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <linux/input.h>
#include <linux/videodev2.h>
#include <sstream>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
namespace penchat_scan {
using namespace hardware_detail;
namespace {
CaptureProfile configured(CaptureProfile p) {
  if (!p.boardIo.section.empty())
    return boardConfig(p,Json::parse(read("/usr/configs/hal_key_config.json")),
                         Json::parse(read("/usr/configs/hal_led_config.json")));
  return p;
}
std::string discoveredKey(unsigned code) {
  std::string selected;
  auto dir=opendir("/dev/input");require(dir,"scan key unavailable");
  while(auto e=readdir(dir)) {
    if(std::string(e->d_name).find("event")!=0)continue;
    const auto path=std::string("/dev/input/")+e->d_name;
    int fd=::open(path.c_str(),O_RDONLY|O_NONBLOCK|O_CLOEXEC);if(fd<0)continue;
    char name[128]{};unsigned char bits[(KEY_MAX+8)/8]{};
    const bool match=io(fd,EVIOCGNAME(sizeof(name)),name)>=0 && std::string(name)=="led_control" &&
      io(fd,EVIOCGBIT(EV_KEY,sizeof(bits)),bits)>=0 && (bits[code/8]&(1u<<(code%8)));
    ::close(fd);
    if(match) {if(!selected.empty()){closedir(dir);throw std::runtime_error("ambiguous scan key");}selected=path;}
  }
  closedir(dir);require(!selected.empty(),"scan key unavailable");return selected;
}
Json rectJson(const v4l2_rect &r) {
  return {{"left",r.left},{"top",r.top},{"width",r.width},{"height",r.height}};
}
v4l2_rect savedRect(const Json &j) {
  for(const auto key:{"left","top","width","height"})
    require(j.at(key).is_number_integer() && j.at(key).get<int64_t>()>=0 &&
        j.at(key).get<int64_t>()<=INT32_MAX,"invalid saved ISP rectangle");
  v4l2_rect r{j.at("left").get<int>(),j.at("top").get<int>(),
      j.at("width").get<unsigned>(),j.at("height").get<unsigned>()};
  require(validIspRect(r),"invalid saved ISP geometry");return r;
}
Json savedVideo(const std::string &path,const char *card=nullptr,bool saveCrop=false) {
  int fd=::open(path.c_str(),O_RDONLY|O_NONBLOCK|O_CLOEXEC);if(fd<0)return Json();
  v4l2_format f{};f.type=V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;v4l2_capability cap{};
  bool valid=(!card || (io(fd,VIDIOC_QUERYCAP,&cap)==0 &&
    std::string(reinterpret_cast<char *>(cap.card))==card &&
    std::string(reinterpret_cast<char *>(cap.driver)).find("rkisp")==0)) && io(fd,VIDIOC_G_FMT,&f)==0;
  if(!valid || f.fmt.pix_mp.width<2 || f.fmt.pix_mp.height<2){::close(fd);return Json();}
  const auto &v=f.fmt.pix_mp;
  Json saved{{"node",path},{"width",v.width},{"height",v.height},{"pixel_format",v.pixelformat},
    {"planes",v.num_planes},{"field",v.field},{"colorspace",v.colorspace},
    {"quantization",v.quantization},{"ycbcr_enc",v.ycbcr_enc},{"xfer_func",v.xfer_func}};
  try {
    if(saveCrop) {
      auto videoIo=[&](unsigned long request,void *value){return io(fd,request,value);};
      const auto bounds=ispRect(videoIo,V4L2_SEL_TGT_CROP_BOUNDS);
      const auto crop=ispRect(videoIo,V4L2_SEL_TGT_CROP);
      require(insideIspRect(crop,bounds),"system ISP crop outside source bounds");
      saved["isp_crop"]=rectJson(crop);saved["isp_bounds"]=rectJson(bounds);
    }
  } catch (...) {::close(fd);throw;}
  ::close(fd);return saved;
}
} // namespace
int acquireScanProcessLock(unsigned waitMs) {
  const char *path = "/tmp/penchat-scanner-" PENCHAT_APP_ID ".lock";
  int fd = ::open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
  if (fd < 0)
    throw std::runtime_error("cannot open scanner process lock");
  const auto end =
      std::chrono::steady_clock::now() + std::chrono::milliseconds(waitMs);
  for (;;) {
    if (flock(fd, LOCK_EX | LOCK_NB) == 0)
      return fd;
    if ((errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR) ||
        std::chrono::steady_clock::now() >= end)
      break;
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
  }
  ::close(fd);
  throw std::runtime_error("another scanner process is still exiting");
}
bool validScanProcessLock(int fd) {
  struct stat opened {
  }, named{};
  return fd >= 0 && fstat(fd, &opened) == 0 &&
         stat("/tmp/penchat-scanner-" PENCHAT_APP_ID ".lock", &named) == 0 &&
         opened.st_dev == named.st_dev && opened.st_ino == named.st_ino &&
         flock(fd, LOCK_EX | LOCK_NB) == 0;
}
CaptureProfile detectedScanProfile() {
  const auto model=read("/proc/device-tree/model");
  auto profile=scanProfile(model,read("/sys/class/video4linux/v4l-subdev2/name")+
                                read("/usr/configs/sensor_cfg.ini"));
  if(profile.supported())return profile;
  // ISP topology may put the DPHY at subdev2 and the sensor at a later node.
  // Only a registry-matched board/sensor pair may become a capture profile.
  auto directory=opendir("/sys/class/video4linux");
  if(!directory)return {};
  std::unique_ptr<DIR,decltype(&closedir)> owner(directory,closedir);
  while(auto entry=readdir(directory)) {
    const std::string name=entry->d_name;
    if(name.find("v4l-subdev")!=0)continue;
    const auto found=scanProfile(model,read("/sys/class/video4linux/"+name+"/name"));
    if(!found.supported())continue;
    if(profile.supported())throw std::runtime_error("ambiguous scan board or sensor");
    // The verified node in the profile must identify this same sensor.
    require(found.sensorNode=="/dev/"+name,"scan sensor topology mismatch");
    profile=found;
  }
  return profile;
}
std::unique_ptr<const ResolvedDeviceProfile> resolveScanProfile(const Json &lease) {
  auto profile=configured(detectedScanProfile());
  validateProfile(profile);
  require(lease.value("profile",std::string())==profile.id,"scan lease profile mismatch");
  if(profile.capture.framing==CaptureFraming::NativeOneToOne)
    require(lease.value("isp_native_geometry",false),"scan ISP geometry journal missing");
  if (profile.capture.initialExposure)
    require(lease.contains("sensor_controls") &&
        lease.at("sensor_controls").at("node")==profile.sensorNode &&
        lease.at("sensor_controls").at("exposure").is_number_integer() &&
        lease.at("sensor_controls").at("analogue_gain").is_number_integer(),
        "scan sensor control snapshot missing");
  if (profile.light==ScanLight::ConfiguredGpio)
    require(profile.gpio==lease.at("gpio_number").get<unsigned>(),"scan light configuration changed");
  if (profile.boardIo.keyDiscovery==KeyDiscovery::NameAndCode)
    profile.keyNode=discoveredKey(profile.keyCode);
  std::vector<std::string> nodes;
  std::vector<IspSourceCrop> sourceCrops;
  if (profile.platform==PlatformKind::Rockchip) {
    if (profile.capture.nodes==NodePolicy::RkIspPaths) {
      for (const auto &entry:lease.at("video_formats")) {
        const auto node=entry.at("node").get<std::string>();
        require(std::any_of(profile.capture.candidates.begin(),profile.capture.candidates.end(),
          [&](const std::pair<std::string,std::string> &candidate){return node==candidate.first;}),
          "unexpected scan ISP node");
        if(profile.capture.framing==CaptureFraming::NativeOneToOne)
          require(insideIspRect(savedRect(entry.at("isp_crop")),savedRect(entry.at("isp_bounds"))),
              "scan ISP geometry snapshot missing or invalid");
        if(profile.regionSource==OpticalRegionSource::SystemMainCrop) {
          const auto candidate=std::find_if(profile.capture.candidates.begin(),profile.capture.candidates.end(),
              [&](const std::pair<std::string,std::string> &p){return p.first==node;});
          const auto b=savedRect(entry.at("isp_bounds")),r=savedRect(entry.at("isp_crop"));
          sourceCrops.push_back({candidate->second,{b.left,b.top,int(b.width),int(b.height)},
              {r.left,r.top,int(r.width),int(r.height)}});
        }
        nodes.push_back(node);
      }
    } else nodes.push_back(profile.videoNode);
    require(!nodes.empty(),"scan capture nodes missing");
  }
  profile=resolvePaperRegion(std::move(profile),sourceCrops);
  return std::unique_ptr<const ResolvedDeviceProfile>(new ResolvedDeviceProfile(std::move(profile),std::move(nodes)));
}
Json scanLeaseSnapshot() {
  const auto profile = configured(detectedScanProfile());
  require(profile.supported(), "unsupported scan board or pen sensor");
  Json j{{"guardians", Json::array()}, {"captures", Json::array()},
         {"profile", profile.id}};
  DIR *d = opendir("/proc");
  require(d, "cannot inspect scan owner");
  while (auto e = readdir(d)) {
    int pid = atoi(e->d_name);
    if (pid <= 1)
      continue;
    bool g = match(pid, "guardian_run", "/usr/bin/runCapFrame");
    bool c = match(pid, "CaptureFrame", "CaptureFrame");
    if (!g && !c)
      continue;
    auto stat = read("/proc/" + std::to_string(pid) + "/stat");
    auto end = stat.rfind(')');
    bool paused = end != std::string::npos && stat.size() > end + 2 &&
                  stat[end + 2] == 'T';
    j[g ? "guardians" : "captures"].push_back(
        {{"pid", pid}, {"start", startTime(pid)}, {"paused", paused}});
  }
  closedir(d);
  require(!j["guardians"].empty(), "scan owner cannot be restored");
  for (auto &p : j["guardians"])
    require(!p["paused"].get<bool>(), "system scanner already paused");
  for (auto &p : j["captures"])
    require(!p["paused"].get<bool>(), "system capture already paused");
  // runCapFrame may still be starting CaptureFrame after our previous release.
  // Taking an empty snapshot would leave that late child outside the lease.
  require(!j["captures"].empty(), "system capture preparing");
  if(profile.boardIo.gpioOwnership==GpioOwnership::RestoreExisting) {
    j["gpio_existed"]=true;
    j["gpio_number"]=profile.gpio;
    const auto base="/sys/class/gpio/gpio"+std::to_string(profile.gpio);
    j["gpio_value"]=read(base+"/value");j["gpio_direction"]=read(base+"/direction");
    require(j["gpio_direction"]=="out\n","S6 scan light not configured");
    require(j["gpio_value"]=="0\n" || j["gpio_value"]=="1\n","S6 scan light state unavailable");
  } else if(profile.capture.nodes==NodePolicy::RkIspPaths) {
    // Opening another virtual ISP node while CaptureFrame starts can invert
    // the kernel media-graph and hardware locks. Save process/GPIO ownership
    // first, then query formats only after the stock capture group has exited.
    j["video_formats"]=Json::array();
    const auto gpio="/sys/class/gpio/gpio"+std::to_string(profile.gpio);
    j["gpio_export_marker"]="/tmp/penchat-scan-gpio-" PENCHAT_APP_ID "-"+std::to_string(getpid())+"-"+
      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count());
    j["gpio_number"]=profile.gpio;j["gpio_existed"]=access(gpio.c_str(),F_OK)==0;
    if(j["gpio_existed"].get<bool>()) {
      j["gpio_value"]=read(gpio+"/value");j["gpio_direction"]=read(gpio+"/direction");
      require(j["gpio_direction"]=="out\n","scan GPIO is not an output");
      require(j["gpio_value"]=="0\n" || j["gpio_value"]=="1\n","scan GPIO state unavailable");
    }
  } else {
    auto saved=savedVideo(profile.videoNode);require(!saved.is_null(),"system capture preparing");
    j["video_format"]=saved;
  }
  if(profile.light==ScanLight::LedClass)j["led_brightness"]=read(profile.ledBrightness);
  return j;
}
void snapshotReservedScanFormats(Json &lease) {
  const auto profile=configured(detectedScanProfile());
  require(profile.capture.nodes==NodePolicy::RkIspPaths&&lease.value("profile",std::string())==profile.id,
          "scan ISP identity changed during handoff");
  auto formats=Json::array();
  for(const auto &candidate:profile.capture.candidates) {
    auto saved=savedVideo(candidate.first,candidate.second.c_str(),
        profile.capture.framing==CaptureFraming::NativeOneToOne);
    if(!saved.is_null())formats.push_back(std::move(saved));
  }
  require(!formats.empty(),"scan ISP capture unavailable");
  lease["video_formats"]=std::move(formats);
  if(profile.capture.framing==CaptureFraming::NativeOneToOne)lease["isp_native_geometry"]=true;
  if (profile.capture.initialExposure) {
    int fd=::open(profile.sensorNode.c_str(),O_RDWR|O_CLOEXEC);
    require(fd>=0,"scan sensor controls unavailable");
    try {
      auto sensorIo=[&](unsigned long request,void *value){return io(fd,request,value);};
      const int exposure=sensorControl(sensorIo,V4L2_CID_EXPOSURE);
      const int gain=sensorControl(sensorIo,V4L2_CID_ANALOGUE_GAIN);
      lease["sensor_controls"]={{"node",profile.sensorNode},{"exposure",exposure},{"analogue_gain",gain}};
    } catch (...) {::close(fd);throw;}
    ::close(fd);
  }
}
void setScanLight(const CaptureProfile &profile, const std::string &gpioExportMarker, bool on) {
  // GPIO ownership differs by board. Never export Y07 driver-owned pins.
  // Configure while arming, then toggle directly without fork/shell latency.
  require(profile.supported(), "unsupported scan light board");
  auto write = [](const char *path, const char *value) {
    int fd = ::open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
      return false;
    size_t size = strlen(value);
    bool okay = ::write(fd, value, size) == ssize_t(size);
    ::close(fd);
    return okay;
  };
  if(profile.light==ScanLight::LedClass) {
    require(!profile.ledOnValue.empty() &&
                write(profile.ledBrightness.c_str(),on?profile.ledOnValue.c_str():profile.ledOffValue.c_str()),
            "cannot switch Y07 scan LED");return;
  }
  const auto number=std::to_string(profile.gpio);
  const auto base="/sys/class/gpio/gpio"+number;
  const auto valuePath=base+"/value";const char *value=valuePath.c_str();
  if (access(value, F_OK) != 0) {
    require(write("/sys/class/gpio/export", number.c_str()), "cannot export scan light");
    if(profile.boardIo.gpioOwnership==GpioOwnership::TrackExport) {
      // Only an export that actually succeeded belongs to this lease. In
      // particular EBUSY must never cause us to unexport a driver's GPIO.
      int marker=::open(gpioExportMarker.c_str(),O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,0600);
      const bool recorded=marker>=0 && ::write(marker,number.data(),number.size())==ssize_t(number.size());
      if(marker>=0)::close(marker);
      if(!recorded) {write("/sys/class/gpio/unexport",number.c_str());throw std::runtime_error("cannot record scan light ownership");}
    }
    require(write((base+"/direction").c_str(), "out"),
            "cannot configure scan light");
  }
  require(write(value,on?profile.ledOnValue.c_str():profile.ledOffValue.c_str()), "cannot switch scan light");
}
bool restoreScanLease(const Json &j) noexcept {
  bool held = false;
  try {
    for (auto &p : j.value("guardians", Json::array())) {
      if (p.value("paused", false) || !same(p) ||
          !match(p["pid"], "guardian_run", "/usr/bin/runCapFrame"))
        continue;
      auto state =
          read("/proc/" + std::to_string(p["pid"].get<int>()) + "/stat");
      auto end = state.rfind(')');
      if (end != std::string::npos && state.size() > end + 2 &&
          state[end + 2] == 'T')
        held = true;
    }
  } catch (...) {
  }
  // A normally exited worker may already have restored the guardian. Do not
  // disturb the replacement CaptureFrame or a newly started system OCR scan.
  if (!held)
    return true;
  CaptureProfile profile;
  try {profile=scanProfileById(j.value("profile",std::string()));} catch (...) {return false;}
  if (!profile.supported()) return false;
  if (profile.light==ScanLight::ConfiguredGpio) {
    try {profile.gpio=j.at("gpio_number").get<unsigned>();} catch (...) {return false;}
  }
  try {
    if(profile.boardIo.gpioOwnership!=GpioOwnership::TrackExport)
      setScanLight(profile,j.value("gpio_export_marker",std::string()),false);
  } catch (...) {
  }
  try {
    if (profile.capture.startup == StartupPolicy::DoubleQuick) {
      int fd = ::open(profile.sensorNode.c_str(), O_RDWR | O_CLOEXEC);
      if (fd >= 0) {
        int zero = 0;
        io(fd, 0x400456ca, &zero);
        io(fd, 0x400456ea, &zero);
        ::close(fd);
      }
    }
  } catch (...) {
  }
  try {
    if(profile.light==ScanLight::LedClass&&j.value("profile",std::string())==profile.id&&j.contains("led_brightness")&&j["led_brightness"].is_string()) {
      const auto value=j["led_brightness"].get<std::string>();int fd=::open(profile.ledBrightness.c_str(),O_WRONLY|O_CLOEXEC);
      if(fd>=0){::write(fd,value.data(),value.size());::close(fd);}
    }
  }catch(...){}
  bool geometryRestored=true;
  const bool strictGeometry=profile.capture.framing==CaptureFraming::NativeOneToOne;
  try {
    auto formats=j.value("video_formats",Json::array());
    if(j.contains("video_format"))formats.push_back(j["video_format"]);
    if(strictGeometry && j.value("isp_native_geometry",false))
      require(!formats.empty(),"system ISP geometry journal empty");
    for (const auto &saved:formats) {
      v4l2_format format{};
      format.type = V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
      auto &f = format.fmt.pix_mp;
      f.width = saved.at("width"); f.height = saved.at("height");
      f.pixelformat = saved.at("pixel_format"); f.num_planes = saved.at("planes");
      f.field = saved.at("field"); f.colorspace = saved.at("colorspace");
      f.quantization = saved.at("quantization"); f.ycbcr_enc = saved.at("ycbcr_enc");
      f.xfer_func = saved.at("xfer_func");
      const auto node=saved.value("node",profile.videoNode);
      if(strictGeometry)require(std::any_of(profile.capture.candidates.begin(),profile.capture.candidates.end(),
          [&](const std::pair<std::string,std::string> &p){return node==p.first;}),"unexpected ISP restore node");
      int video = ::open(node.c_str(), O_RDWR | O_NONBLOCK | O_CLOEXEC);
      if(video<0){if(strictGeometry)geometryRestored=false;continue;}
      try {
        const bool formatted=io(video,VIDIOC_S_FMT,&format)==0;
        if(strictGeometry) {
          require(formatted && f.width==saved.at("width") && f.height==saved.at("height") &&
              f.pixelformat==saved.at("pixel_format"),"system ISP format restore failed");
          auto videoIo=[&](unsigned long request,void *value){return io(video,request,value);};
          require(sameIspRect(ispRect(videoIo,V4L2_SEL_TGT_CROP_BOUNDS),savedRect(saved.at("isp_bounds"))),
              "ISP source bounds changed during restore");
          setIspCrop(videoIo,savedRect(saved.at("isp_crop")));
          v4l2_format current{};current.type=V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE;
          require(io(video,VIDIOC_G_FMT,&current)==0 &&
              current.fmt.pix_mp.width==saved.at("width") &&
              current.fmt.pix_mp.height==saved.at("height") &&
              current.fmt.pix_mp.pixelformat==saved.at("pixel_format") &&
              current.fmt.pix_mp.num_planes==saved.at("planes"),"system ISP output changed during crop restore");
        }
      } catch (...) {if(strictGeometry)geometryRestored=false;}
      ::close(video);
    }
  } catch (...) {
    if(strictGeometry)geometryRestored=false;
  }
  try {
    if (profile.capture.initialExposure && j.contains("sensor_controls")) {
      const auto &saved=j.at("sensor_controls");
      const auto leaf=profile.sensorNode.substr(profile.sensorNode.find_last_of('/')+1);
      require(saved.at("node")==profile.sensorNode &&
          read("/sys/class/video4linux/"+leaf+"/name").find(profile.sensor)!=std::string::npos,
          "scan sensor restore identity changed");
      int fd=::open(profile.sensorNode.c_str(),O_RDWR|O_CLOEXEC);
      if(fd<0 && strictGeometry)geometryRestored=false;
      if (fd>=0) {
        try {
          auto sensorIo=[&](unsigned long request,void *value){return io(fd,request,value);};
          setSensorControl(sensorIo,V4L2_CID_EXPOSURE,saved.at("exposure").get<int>());
          setSensorControl(sensorIo,V4L2_CID_ANALOGUE_GAIN,saved.at("analogue_gain").get<int>());
        } catch (...) {::close(fd);throw;}
        ::close(fd);
      }
    }
  } catch (...) {
    if(strictGeometry)geometryRestored=false;
  }
  try {
    if(profile.boardIo.gpioOwnership!=GpioOwnership::Retain && j.contains("gpio_number")) {
      const auto number=std::to_string(j.at("gpio_number").get<unsigned>());
      const auto marker=j.value("gpio_export_marker",std::string());
      const bool owned=!marker.empty() && read(marker)==number;
      if(j.value("gpio_existed",false) || owned) {
        const auto path=j.value("gpio_existed",false)?"/sys/class/gpio/gpio"+number+"/value":"/sys/class/gpio/unexport";
        const auto value=j.value("gpio_existed",false)?j.value("gpio_value",std::string("0")):number;
        int fd=::open(path.c_str(),O_WRONLY|O_CLOEXEC);
        if(fd>=0){::write(fd,value.data(),value.size());::close(fd);}
      }
      if(owned)::unlink(marker.c_str());
    }
  }catch(...){}
  if(!geometryRestored)return false; // Lights are restored; retain the paused owner and recovery lease.
  try {
    for (auto &p : j.value("guardians", Json::array()))
      if (!p.value("paused", false) && same(p) &&
          match(p["pid"], "guardian_run", "/usr/bin/runCapFrame"))
        if(kill(p["pid"].get<int>(), SIGCONT)<0)return false;
  } catch (...) {
    return false;
  }
  return true;
}
bool scanLeaseRestored(const Json &snapshot) noexcept {
  try {
    for(const auto &p:snapshot.value("guardians",Json::array())) {
      if(!same(p)||!match(p.at("pid"),"guardian_run","/usr/bin/runCapFrame"))continue;
      const auto state=read("/proc/"+std::to_string(p.at("pid").get<int>())+"/stat");
      const auto end=state.rfind(')');
      if(end==std::string::npos||state.size()<=end+2||state[end+2]=='T')return false;
    }
    return true;
  }catch(...){return false;}
}
} // namespace penchat_scan
