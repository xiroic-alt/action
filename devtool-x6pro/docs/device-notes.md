# 设备实测笔记（YDPX6-2 / X6 Pro）

> 全部数据来自真机实测（2026-12）。**换机型或换固件必须重测**，不要照抄。

## 基础画像

```yaml
model: 有道词典笔 X6 Pro（YDPX6-2）
soc: Rockchip RK3562（armv8，4×A35）
os: Buildroot Linux 5.10.160 aarch64
glibc: 2.36（Buildroot stable release）
firmware: PenOS 4.3.5（Build_Time 2025-11-26）
framework: Falcon / QuickJS（Weex + Vue 2.6.12，JS framework 0.0.32）
host: YoudaoDictionaryPen-215
```

## 屏幕

| 项 | 值 |
|---|---|
| 逻辑分辨率 | **960 × 266**（横屏，框架 `setViewPort(960)`） |
| 物理面板 | 480 × 960（竖屏） |
| 背光 | `/sys/class/backlight/backlight/brightness`，**5 = 息屏，200 = 亮** |
| 截图 | `miniapp_cli capture <path>` |

### 息屏语义

```sh
/bin/hal-screen state
# 亮：screen_state:0 sys_br:78 bl_br:110 map2brightness:110
#     get_screen_state: SCREEN_ON
# 灭：screen_state:4 sys_br:78 bl_br:5  map2brightness:110
#     get_screen_state: SCREEN_OFF
```

`hal-screen` 是框架自带的屏幕管理工具，**比直接写 sysfs 背光可靠**：

| 命令 | 作用 |
|---|---|
| `hal-screen on` | 点亮（还会重新扫描输入设备，息屏后触摸失灵时有用） |
| `hal-screen off` | 息屏 |
| `hal-screen keep` | 点亮并保持 30 秒（做常亮守护用） |
| `hal-screen state` | 查状态 |
| `hal-screen bright_time [n]` | 息屏超时（当前 60 秒；固件管理，改了会被重置） |

## 触摸

```sh
cat /proc/bus/input/devices
# fts_ts → /dev/input/event1
# ABS_MT_POSITION_X: 0..480   ABS_MT_POSITION_Y: 0..960   ← 竖屏物理坐标
```

逻辑 → 物理换算（`tools` 里没有，用 `scripts/` 自带的方式或 touchinfo）：

```sh
phys_x = logical_y + 107      # 界面上边距
phys_y = 959 - logical_x
```

注入示例：

```sh
touchinfo /dev/input/event1 tapL 640 73   # 逻辑坐标
```

> **框架重启后第一次触控注入无效**，第二次才生效。调试时别误判成坐标错。

## WiFi

```sh
iw dev wlan0 get power_save     # on / off
iw dev wlan0 set power_save off
wpa_cli -i wlan0 status         # wpa_state=COMPLETED
cat /dev/bes2600                # dpd_calied:1 wifi_opened:1 bt_opened:1
```

实测结论：

- **息屏 60 秒，WiFi 不会断**。`wifi-manager` 收到屏幕状态事件后没有关 wlan0
  （`wifi_opened` 恒为 1，wpa_supplicant 不换 pid）。
- 真正影响开发的是 **802.11 Power Save**：息屏前后 `power_save` 恒为 `on`，
  开启 PS 后芯片进 doze，表现为 ping 抖动、SSH 卡顿、偶发掉线重连。
- `iw dev wlan0 set power_save off` 之后，**息屏 20s 不会被 wifi-manager 改回去**
  （它不碰这个属性），但 **WiFi 重新关联 AP 后驱动会复位为 on** → 所以需要守护。

驱动与守护进程：

```sh
ps | grep -E 'wpa_supplicant|wifi-manager|guardian_run'
# guardian_run → runWpas / runWifiMgr（固件自己的看门狗）
# wifi-manager 通过 /dev/bes2600 控制芯片上下电
```

## SSH

```sh
ls -l /sbin/sshd          # OpenSSH 8.8p1
```

要点：

- `/etc` 是 **erofs 只读** → root 口令改不了，要用密码登录得 bind mount 一份
  `/etc/shadow` 副本上去（**在 C 里做**，交给 shell 处理哈希会被二次展开搞坏）。
- 这个 sshd **没编 PAM**：传 `-o UsePAM=no` 会直接报 `Unsupported option UsePAM` 起不来。
- `PasswordAuthentication=yes` + `KbdInteractiveAuthentication=no`，
  没 PAM 时 OpenSSH 自己读 `/etc/shadow` 校验。
- host key 与 `authorized_keys` 放 `/userdisk/ssh/`，用 `-h` / `-o AuthorizedKeysFile=` 指过去。
- 守护化用 `fork + setsid + 重定向日志 + execv`，**不要** `sh -c "sshd &"`（会被 PTY 会话带走）。
- 停 sshd **按 pid 文件杀**，别 `pkill -f 'sshd -D -p'`（会匹配到自己然后自杀）。

## 文件系统

| 路径 | 属性 | 说明 |
|---|---|---|
| `/` | erofs 只读 | 改不了 |
| `/etc` | **erofs 只读** | `[ -w ]` 对 root 返回 true，但实际写入报 Read-only FS |
| `/userdisk` | ext4 可写持久 | 唯一能放东西的地方 |
| `/userdata` | 123M，**已用 73%** | 别往上堆东西 |
| `/run/sshd` | 需自建 | sshd 的 pid 目录 |

## miniapp 运行时

| 项 | 值 |
|---|---|
| 安装落点 | `/userdisk/miniapp/data/mini_app/pkg/<appid>/a/` |
| 活跃槽 | `/userdisk/miniapp/resources/slot_info.sh`（内容 `_a` 或 `_b`） |
| 插件目录 | `<slot>/libs/`（框架会改名成 `libjsapi_<name>_<hash>.so`） |
| ABI 目录 | 官方包用 `libs/arm64-orange`，没有该目录时回退 `libs/arm64` |
| 系统 JS 库 | `/usr/lib/libquickjs.so`（**版本 2020-07-05**） |
| 框架日志 | `/data/applog/YD_PEN_APP.log` |
| 其它日志 | `/data/applog/DictPen_*.log`、`Capframe_*.log` |

### miniapp_cli

```sh
miniapp_cli install /tmp/app.amr          # 返回 {"appid": "...", "ret": 0}
miniapp_cli uninstall <appid>
miniapp_cli start <appId> --<page>        # 页面名带 -- 前缀
miniapp_cli capture /path/shot.png
miniapp_cli memoryApp                     # 看各 app / page 实例的内存占用
```

- 覆盖安装**不会**重新提取 `libs/*.so` → 原生插件要生效必须先 uninstall。
- `miniapp_cli start` 的页面名参数：帮助写的是 `--{page}`，但框架实际会把
  `--index` 当成页面名（`memoryApp` 里显示 `Page(--index)`），且只会加载
  `meta.pages` 的第一个页面。要切页得用 `navTo`，或者做成主页里的面板。

### 框架的隐式契约（自研 entry）

缺一个就起不来：

1. `$falcon.__AppClazz = App`（App 继承 `$falcon.App`）
2. `App.meta = { name, version, isSingleJsBundle, pages, options }`
3. `$falcon.__loadModuleDefault = m => m && m.default !== undefined ? m.default : m`
4. `$falcon.__KEYFRAMES = $falcon.__KEYFRAMES || {}`
5. `onLaunch` 里 `$falcon.useDefaultBasePageClass(BasePage)`

页面生命周期钩子（`onLoad/onShow/onHide/onUnload`）**必须写在 `methods` 里**，
写成顶层函数时 `this` 是页面实例而非 Vue 实例，会导致页面被销毁。
