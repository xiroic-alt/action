# OpenFalcon PenChat 扫描功能与一条龙自动测试

## 1. 方案概述

MELON（X6 Pro）的扫描拼接不再使用 `pintu_32` 几何模型，改用 OpenCV 相位相关做帧间配准：

- `native/scanner/engine/src/phase_geometry.hpp`：`PhaseTracker`，对相邻帧 80×144 灰度图做 Hann 窗相位相关，输出与 `y07::DecodedFrame` 同结构的 `dx/dy`；
- `native/scanner/engine/src/stream.cpp`：`npuLoop` 中把 RKNN 推理替换为 `PhaseTracker`，窗口切分（32/24/8）、画布、导出逻辑保持不变；
- `native/scanner/src/profile.hpp`：MELON 使用 `OpticalRotation::None`（0°），`maxFps=0`（最高帧率）；
- `native/scan_bridge.c`：原生桥；`start(outDir, baseDir, replayDir)` 第三个参数用于自动测试回放；
- `app/src/pages/ScanView.vue`：扫描页；标题栏有「用图 / 重扫」文字按钮（底部按钮区在当前宿主上点击不生效）。

### 关键行为

- 方向：0° 横向（`Rotation::None`），导出即横向图，不再旋转；
- 纵向锁定：相位相关只取横向位移，`dy=0`，避免垂直噪声累积造成上下重影；
- 帧率：最高帧率（`maxFps=0`）；
- 审查页：`用图` 加入聊天、`重扫` 重新扫描、`‹` 返回；
- 重扫：`discardImage` 干净重启扫描器，并用 `sessionStart` 过滤旧结果文件，避免被旧图拉回待审查页。

## 2. 构建

- 扫描器：`penchat-melon` 分支，GitHub Actions `build-penchat.yml`，产物 `assets/bin/penchat-scanner`；
- 应用：`openfalcon-penchat` 分支，`app/` + `native/scan_bridge.c`；本机可用 OpenFalcon-SDK 本地打包（`falcon pack` / `falcon verify`）。

## 3. 自动测试（无需人工划扫）

### 原理

扫描器支持 `--replay <dir>`：不打开摄像头、不申请硬件租约（mock 灯控/硬件路径），
模拟一次按压 → 按 30fps 逐帧送入 `frame_XXXX.pgm`（640×480 灰度）→ 松手 → 走完整拼接/导出链路。
原生桥的 `start(outDir, baseDir, replayDir)` 会把该目录传给扫描器，扫描页提供 `startReplay(dir)`。

### 运行

```bash
export PEN_PASSWORD='...'
python3 tools/scan_e2e_test.py \
  --ip <笔的IP> \
  --app out/org.openpen.penchat.amr \
  --scanner assets/bin/penchat-scanner \
  --frames replay_frames.tar.gz \
  --replay-dir /tmp/penchat-replay
```

测试项：SSH 连接、安装扫描器/应用、安装回放帧、打开扫描页、就绪、
回放出图、图片尺寸（≥1400×480）、`重扫`、`用图`、`退出`。

### 生成回放帧

```bash
python3 tools/make_replay_frames.py good_scan.png replay_frames --step 18
tar czf replay_frames.tar.gz -C . replay_frames
```

**帧数规则**：扫描器窗口是 32/24/8，回放帧数必须满足 `32 + 24*k`（32、56、80…）。
否则末尾窗口会报 `window_range_mismatch`，只能拼出前半段（例如 52 帧只能得到约 1100px 宽）。

## 4. 已知限制

- 底部按钮区（y≈205~245）在当前 OpenFalcon 宿主上点击不生效（顶部返回箭头可用），已用标题栏文字按钮规避；
- 相位相关为纯平移配准，纵向锁定为 0；仅适合横向字行扫描；
- 回放测试验证的是拼接/导出/UI 流程，不覆盖摄像头与笔头键硬件。
