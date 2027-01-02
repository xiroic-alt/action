#include "internal.hpp"
#include <opencv2/imgproc.hpp>
#include <cassert>
#include <iostream>
using namespace pen::stream;
static cv::Mat scene() {
  cv::Mat s(324,900,CV_8UC1,cv::Scalar(190));
  const char *lines[]={"Cherry quick brown fox 0123456789","Frame selection should retain text","Different words prevent ambiguity"};
  for(int y=0;y<3;++y)cv::putText(s,lines[y],cv::Point(4,80+y*80),cv::FONT_HERSHEY_SIMPLEX,1.1,cv::Scalar(24),2,cv::LINE_AA);
  return s;
}
static cv::Mat frame(const cv::Mat &s,int x,cv::RNG &rng,double yaw=0) {
  cv::Mat f=s(cv::Rect(x,0,180,324)).clone();
  if(yaw) {
    cv::Mat turned;
    cv::warpAffine(f,turned,cv::getRotationMatrix2D(cv::Point2f(90,162),yaw,1),f.size(),cv::INTER_LINEAR,cv::BORDER_CONSTANT,cv::Scalar(190));
    f=std::move(turned);
  }
  for(int y=0;y<f.rows;++y)for(int x=0;x<f.cols;++x)
    f.at<uint8_t>(y,x)=uint8_t(std::max(0,std::min(255,int(f.at<uint8_t>(y,x))+rng.uniform(-7,8))));
  return f;
}
int main() {
  const auto paper=scene();
  for(double yaw:{0.,8.,-8.})for(int denominator:{0,4,1}) {
    cv::RNG rng(17);Selection select;std::vector<int> chosen;
    for(int i=0;i<240;++i)if(select.acceptMotion(frame(paper,denominator?i/denominator:0,rng,yaw)))chosen.push_back(i);
    if(select.motionTail()&&(chosen.empty()||chosen.back()!=239))chosen.push_back(239);
    assert(!chosen.empty()&&chosen.front()==0);
    if(!denominator)assert(chosen.size()<=4);
    else {
      assert(chosen.size()<120&&chosen.back()==239);
      for(size_t i=1;i<chosen.size();++i)assert((chosen[i]-chosen[i-1])/denominator<=32);
    }
    std::cout<<"yaw="<<yaw<<" motion_divisor="<<denominator<<" raw=240 selected="<<chosen.size()<<'\n';
  }
  Selection changed;cv::RNG rng(2);
  assert(changed.acceptMotion(frame(paper,0,rng)));
  cv::Mat another(324,180,CV_8UC1);
  rng.fill(another,cv::RNG::UNIFORM,0,256);
  assert(changed.acceptMotion(another)); // Uncertain/new imagery is kept, not throttled.
  for (int spacing : {18,20,22,24,26,27,28,30,32,36,40,45,50,54,60,72,90}) {
    cv::Mat grid(324, 180, CV_8U, cv::Scalar(190));
    for (int i = 0; i < grid.cols; i += spacing)
      cv::line(grid,{i,0},{i,323},cv::Scalar(70),2);
    for (int i = 0; i < grid.rows; i += spacing)
      cv::line(grid,{0,i},{179,i},cv::Scalar(70),2);
    Selection stationary;
    cv::RNG noise(44);
    int count = 0;
    for (int i = 0; i < 240; ++i) {
      auto input = grid.clone();
      for (auto &pixel : cv::Mat_<uint8_t>(input))
        pixel += noise.uniform(-7,8) + (i % 2 ? 3 : -3);
      count += stationary.acceptMotion(input);
    }
    assert(count >= 1 && count <= 4);
  }
  for (int x : {8,100}) for (int y : {27,145,312}) {
    cv::Mat image(324,180,CV_8U,cv::Scalar(43));
    cv::putText(image,"123",{x,y},0,1,cv::Scalar(5),2);
    Selection edge;
    penchat_scan::DarkPaperTone tone;
    assert(edge.acceptMotion(image,&tone));
  }
  Selection empty;assert(!empty.acceptMotion(cv::Mat(324,180,CV_8UC1,cv::Scalar(100))));
}
