#include "ocr_image.hpp"
#include <opencv2/imgproc.hpp>
#include <cassert>
#include <cstring>
#include <iostream>
using namespace penchat_scan;
int main() {
  for(auto size:std::vector<std::pair<int,int>>{{1,1},{3,70},{1600,480},{640,320},{160,20},{32,128},{4000,595}}) {
    const int w=size.first,h=size.second;cv::Mat source(h,w,CV_8UC1);
    for(int y=0;y<h;++y)for(int x=0;x<w;++x)source.at<uint8_t>(y,x)=uint8_t(x*37+y*53);
    auto raster=ocrImage(w,h,size_t(w)*h+size_t(w)*9,[&](int y,uint8_t *row){assert(y>=0&&y<h);memcpy(row,source.ptr(y),w);});
    assert(raster.height==std::min(64,h));
    cv::Mat reference;cv::resize(source,reference,cv::Size(raster.width,raster.height),0,0,cv::INTER_AREA);
    for(int y=0;y<raster.height;++y)for(int x=0;x<raster.width;++x)
      assert(std::abs(int(raster.pixels[size_t(y)*raster.width+x])-reference.at<uint8_t>(y,x))<=1);
    bool failed=false;try {ocrImage(w,h,0,[](int,uint8_t*){assert(false);});}catch(...){failed=true;}assert(failed);
  }
  bool failed=false;try {ocrImage(10,100,10000,[](int,uint8_t*){throw std::runtime_error("cancelled");});}catch(...){failed=true;}assert(failed);
  for (int height : {324,448}) for (int stroke=1; stroke<=4; ++stroke) {
    for (int start=0; start<=height-stroke; ++start) {
      int rows=0;
      auto image=ocrImage(8,height,8192,[&](int y,uint8_t *p) {
        assert(y==rows++);
        memset(p,y>=start && y<start+stroke ? 0 : 255,8);
      });
      assert(rows==height);
      assert(*std::min_element(image.pixels.begin(),image.pixels.end())<255);
    }
  }
  std::cout<<"OCR_RASTER_AREA_WHOLE_BOUNDS_ADMISSION_AND_CANCELLATION_OK\n";
}
