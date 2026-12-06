# 开发者工具（devtool-x6pro）

面向**有道词典笔 X6 Pro**（YDPX6-2 / RK3562 / PenOS 4.3.5）的 Falcon/QuickJS 小程序，
把开发期最烦人的三件事收进一个界面：**SSH 随时能连、WiFi 息屏不休眠、屏幕不自动黑掉**。

> 实验性项目，仅供学习与自用参考。请充分测试后再决定是否采用。

---

## 功能

| 功能 | 说明 | 是否影响系统其它功能 |
|---|---|---|
| **SSH 开关** | 笔上跑 OpenSSH sshd（root 密码登录），app 退出/被杀都不影响 | 否，独立守护进程 |
| **固化开关** | 开机自动拉起 SSH（也可让 WiFi 保活 / 屏幕常亮随开机恢复） | 否，只写 `/userdisk` 下的文件 |
| **WiFi 保活** | 关掉 802.11 `power_save`，息屏后 WiFi 不进 doze，ping/SSH 不卡顿 | 否，只改 `power_save` 一个属性 |
| **屏幕常亮** | 开发时不让屏幕自动黑掉（黑屏后框架暂停渲染、截图空白、触摸失灵） | 否，用框架自己的 `hal-screen keep` |
| **一键还原** | 把本工具做过的所有改动全部撤销，系统回到初始状态 | — |
| **自检面板** | 12 项自动检查，两列显示结果 | 只读 |

三个开关**相互独立**：关掉 SSH 不会抹掉固化设置，关掉 WiFi 保活不会动 SSH。

---

## 快速开始

1. 桌面上打开「**开发者工具**」
2. 点「**开启 SSH**」——按钮变红表示正在运行
3. 电脑上连接：

```bash
ssh root@192.168.1.168 -p 2222
# 密码：ydpen2026
```

界面右侧常显当前地址（IP 变化时自动更新）。

> 想在息屏后继续连：把「WiFi 保活」也打开。
> 想让这些在重启后自动恢复：再打开「固化」。

---

## 目录结构

```
devtool-x6pro/
├── src/                    # miniapp 页面源码（ESM，Vue 2 SFC 风格，Weex 方言）
│   ├── app.js              # 入口：$falcon.App + meta（框架的隐式契约，见 docs/）
│   ├── BasePage.js         # 页面基类：生命周期转发 + 资源释放
│   ├── index.js            # 主页页面模块
│   ├── Component.js        # 主页 Vue 组件（960×266 横屏布局）
│   ├── selftest.js         # 自检页面模块
│   └── SelfTest.js         # 自检页面组件（12 项检查）
├── native/
│   ├── sshctl.c            # 原生 jsapi 插件（模块名 sshctl）
│   └── quickjs/            # QuickJS 2020-07-05 头文件（版本必须与宿主一致）
├── scripts/
│   ├── build.sh            # 一键构建（插件 → 字节码 → .amr → 安装）
│   ├── pack_amr.py         # .amr 打包器（manifest + cert + zip）
│   └── selftest_hook.py    # 开机钩子插入/撤销逻辑的离线自测
├── tools/
│   └── jsfmc               # 笔上运行的 JS → .js.bin 编译器（用笔自己的 QuickJS 编）
├── dist/
│   ├── devtool-2.2.5.amr   # 可直接安装的成品
│   └── app_icon.png
└── docs/
    ├── device-notes.md     # 设备实测画像与数据
    └── pitfalls.md         # 踩坑记录（含几个会伤系统的坑）
```

---

## 构建

需要：Linux、adb（已 root 的笔）、zig 0.13+（aarch64 交叉编译）。

```bash
export PEN_SERIAL=192.168.1.168:5555
export ZIG=/opt/tools/zig/zig

./scripts/build.sh                    # 只构建 → dist/devtool-<ver>.amr
./scripts/build.sh --version 2.2.6
./scripts/build.sh --install          # 构建 + 装到笔上并启动
```

构建链路（每一步都不能省）：

```
sshctl.c ──zig cc──▶ libjsapi_sshctl.so ──┐
                                           ├─ pack_amr.py ─▶ devtool.amr
src/*.js ──笔上 jsfmc──▶ *.js.bin ─────────┘
```

⚠️ **页面 JS 必须在笔上编译**（用 `tools/jsfmc`）。厂商给 QuickJS 打过补丁，
上游 `qjsc` 编出来的字节码宿主加载不了。

⚠️ **覆盖安装不会重新提取 `libs/*.so`**。要让原生插件生效必须先
`miniapp_cli uninstall <appid>` 再 `install`。

---

## 插件 API

```js
import { SshCtl } from 'sshctl';

SshCtl.start(port?, pubkey?)  // { ok, running, port, addr, msg }
SshCtl.stop()                 // { ok, running:false }
SshCtl.status()               // { running, port, persist, ip, addr,
                               //   wifiKeep, wifiPsOff, wifiGuardAlive,
                               //   screenKeep, screenGuardAlive, screenOn }
SshCtl.setPersist(on)         // { ok, persist }   固化开关
SshCtl.wifiKeepOn()           // { ok, msg }       WiFi 保活开
SshCtl.wifiKeepOff()          // { ok, msg }       WiFi 保活关（还原省电）
SshCtl.screenOn()             // { ok, state }     立即亮屏
SshCtl.screenOff()            // { ok, state }     立即息屏
SshCtl.screenKeepOn()         // { ok, msg }       屏幕常亮开
SshCtl.screenKeepOff()        // { ok, msg }       屏幕常亮关
SshCtl.restoreAll()           // { ok, msg }       一键还原全部改动
```

---

## 安全边界（重要）

这套东西会改系统状态，所以刻意做了这些约束：

- **不写 `/etc`**。实测 `/etc` 是 erofs 只读，root 也写不进去（`[ -w ]` 返回 true 是假象）。
  固化只写 `/userdisk/skip_re/skip_login.sh`（固件 `S99_run_test_scripts` 开机时执行它）。
- **钩子幂等、可撤销**。若该文件已被别的工具（如 keeper）占用，**不覆盖**，
  只在 shebang 后插入两行；撤销时精确删回，原有内容一行不动。
- **守护进程必须 `fork` + 立即 `execve`**。框架是多线程进程 + Wayland 客户端，
  在里面 fork 却不 exec 会继承整个进程映像（实测挂出过 5 个 `miniapp` 副本），
  是会伤系统的写法。见 `docs/pitfalls.md`。
- **只动一个属性**。WiFi 保活只写 802.11 `power_save`，不碰 wpa_supplicant /
  wifi-manager / 路由表 / DNS。
- **一键还原**。停守护、还原 `power_save=on`、卸载 shadow bind mount、
  停 sshd、删除钩子文件、配置归零。

> ⚠️ 密码版 SSH = **局域网内知道口令的人都能拿到 root**。只在可信网络里用。
> 长期用建议配公钥（`/userdisk/ssh/authorized_keys`，插件的 `start(port, pubkey)` 支持）。

---

## 许可

MIT。源码、逆向笔记与工具仅用于自己设备的改造研究。
