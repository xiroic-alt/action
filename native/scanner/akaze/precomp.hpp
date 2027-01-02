#pragma once
// CPU-only integration shim for the unchanged, SHA-pinned OpenCV 3.4.3
// AKAZE subset. Keep the public core/imgproc ABI of each existing target.
#include <algorithm>
#include <opencv2/core.hpp>
#include <opencv2/core/hal/hal.hpp>
#include <opencv2/core/ocl.hpp>
#include <opencv2/core/utility.hpp>
#include <opencv2/features2d.hpp>
#include <opencv2/imgproc.hpp>

// The subset accepts Mat only; no GPU program or private instrumentation API
// is linked and no process-global OpenCL state is changed.
#define CV_INSTRUMENT_REGION()
#define CV_OCL_RUN(...)
namespace cv {
namespace ocl {
inline bool isOpenCLActivated() { return false; }
} // namespace ocl
} // namespace cv
// Exact sortable-float transform from OpenCV 3.4.3 core/private.hpp:109,
// under the same OpenCV BSD license (see scanner/NOTICE).
#define CV_TOGGLE_FLT(x) ((x) ^ ((int)(x) < 0 ? 0x7fffffff : 0))
