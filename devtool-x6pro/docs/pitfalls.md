# 踩坑记录

> 每一条都是真机实测出来的，代价各不相同。前三条**会伤系统**，优先看。

---

## 🔴 1. 在框架进程里 `fork` 却不 `exec` —— 会伤系统

**症状**：框架 `miniapp` 进程下面挂着好几个一模一样的 `miniapp` 副本：

```sh
$ ps | grep miniapp
977  root  10:20 /usr/bin/miniapp     ← 主框架
1053 root  0:01 /usr/bin/miniapp     ← 副本
1083 root  0:01 /usr/bin/miniapp     ← 副本
3988 root  0:01 /usr/bin/miniapp     ← 副本
```

**原因**：框架是**多线程进程**（实测 52 线程）+ Wayland 客户端。
`fork()` 出来的子进程会继承整个进程映像：内存翻倍、继承的线程/锁状态是「冻结」副本
（子进程里一旦调用 `malloc`/`fopen` 就可能死锁）、还连着同一个 Wayland 连接。

**更糟的是**：副本的 cmdline 与主框架完全一样，**根本没法用 cmdline 区分**，
判活逻辑和「一键还原」全部失效（`kill` 掉的是副本还是主框架？分不清）。

**正确写法**：`fork` → 立即 `execve` 一个独立脚本。fork 与 exec 之间只调用
async-signal-safe 的函数（`setsid`/`open`/`dup2`/`execve`）：

```c
pid_t child = fork();
if (child == 0) {
    setsid();
    int fd = open(logfile, O_WRONLY | O_CREAT | O_APPEND, 0600);
    if (fd >= 0) { dup2(fd, 1); dup2(fd, 2); }
    execve("/bin/sh", (char *[]){ "/bin/sh", "/userdisk/ssh/wifi-keepalive.sh", NULL },
           (char *[]){ "PATH=/usr/sbin:/usr/bin:/sbin:/bin", NULL });
    _exit(127);
}
```

判活改用 **pid 文件 + `kill -0`**（脚本自己写 `echo $$ > pidfile`，pid 精确），
不要靠 cmdline 匹配。

---

## 🔴 2. 把固件脚本副本写进开机钩子 —— 无限递归 fork

**症状**：开机后进程数暴涨。

**原因**：早期版本读的是 `/etc/init.d/S99_run_test_scripts`（只读，读没问题），
却因为写不进去而 fallback 把内容写到了 `/userdisk/skip_re/skip_login.sh`。
结果钩子里变成了固件脚本的副本，而副本的 `start` 分支会**再次执行自己**：

```sh
# 固件 S99_run_test_scripts 开机时执行 skip_login.sh
# 副本里也有：start() { /userdisk/skip_re/skip_login.sh & }
#   → 副本走 start 分支 → 又执行副本 → 无限递归
```

**正确写法**：钩子文件里只放我们自己的内容，绝不包含固件脚本逻辑；
并且要能识别「文件是固件副本」并重写为纯净版。

---

## 🔴 3. autostart.sh 里守护脚本没放后台 —— 后续分支全不执行

**症状**：WiFi 保活起来了，但屏幕常亮死活起不来。

**原因**：

```sh
if [ "$wifi_keep" = "1" ]; then
  [ -x /userdisk/ssh/wifi-keepalive.sh ] && /userdisk/ssh/wifi-keepalive.sh >/dev/null 2>&1
fi                       # ↑ 少了 &，守护脚本是无限循环 → 这里卡死
if [ "$screen_keep" = "1" ]; then
  ...                                    # ← 永远执行不到
fi
```

**正确写法**：守护脚本都是无限循环，必须 `setsid ... &` 放后台，
`autostart.sh` 自己要能立即退出。

---

## 🟠 4. `/etc` 是只读的，`[ -w ]` 返回 true 是假象

```sh
$ ls -la /etc/init.d/S99_run_test_scripts
-rwxr-xr-x 1 root root 478 ...        # 看起来可写

$ [ -w /etc/init.d/S99_run_test_scripts ] && echo W
W                                       # ← 骗人

$ echo x >> /etc/init.d/S99_run_test_scripts
/bin/sh: can't create ...: Read-only file system
```

`[ -w ]` 只看权限位，root 在只读挂载上照样返回 true。
**固化只能写 `/userdisk`**（固件 `S99_run_test_scripts` 会执行
`/userdisk/skip_re/skip_login.sh`，该文件存在才跑）。

---

## 🟠 5. 钩子插在 `exit $?` 后面 = 永远执行不到

固件脚本结尾是：

```sh
case "$1" in ... esac

exit $?
```

把调用行追加到文件末尾 → 在 `exit $?` **之后** → 永远跑不到。

而且 `case` 分支里缩进的 `exit 1` 不能当成顶层 exit（否则会插到 case 内部）。
判定顶层 exit 的条件：**行首无空白** + `exit` 后面是空白或行尾
（排除 `exitcode` 这种以 exit 开头的其它命令）。

---

## 🟠 6. 覆盖安装不重新提取 `libs/*.so`

同一 appid 再次 `install` 只更新 JS，**原生插件不会重新解包**。
症状：装了新插件，功能却完全没变。

**必须** `miniapp_cli uninstall <appid>` → 等 2 秒 → `miniapp_cli install`。

---

## 🟡 7. `miniapp_cli start` 的页面名参数

```sh
miniapp_cli start <appId> --<page>     # 帮助写的是带 --
```

实测框架会把 `--index` **当成页面名**（`miniapp_cli memoryApp` 里显示
`Page(--index)`），而且只加载 `meta.pages` 的第一个页面。
想切到第二个页面：要么用 `$falcon.navTo`，要么干脆做成主页里的一个面板
（本项目选了后者，自检面板就是主页里的一个切换视图）。

---

## 🟡 8. 截图前必须先亮屏

息屏时框架暂停渲染，`miniapp_cli capture` 拿到的截图几乎是纯黑
（1KB 左右的 PNG）。

```sh
echo 200 > /sys/class/backlight/backlight/brightness   # 或 /bin/hal-screen on
```

另外 `miniapp_cli captureFB` 在息屏时直接返回 `ret:-1`。

---

## 🟡 9. 框架重启后第一次触控注入无效

`killall miniapp` 后重新启动，第一次 `touchinfo` 注入没反应，第二次才生效。
调试时容易误判成「坐标算错了」。

---

## 🟡 10. 框架里改了版本号，页面显示还是旧的

框架有**模块缓存**，改完字节码必须 uninstall + install，
只覆盖安装时框架可能仍在用旧的 `app.js.bin`。
另外「内存里的实例」也要清（`killall miniapp`），否则 `memoryApp` 里
还能看到旧实例的 `Page(--index)`。

---

## 🟡 11. `hal-screen on` 在 adb shell 里可能阻塞

它会扫描输入设备（打印 `device fts_ts has evt type 3`），偶尔在 adb shell
里卡住不返回。自动化脚本里改用直接写背光更稳：

```sh
echo 200 > /sys/class/backlight/backlight/brightness
```

（但**应用内**要用 `hal-screen`，因为框架的状态机需要同步，
否则会出现「背光亮但框架以为息屏」→ 页面不渲染。）

---

## 🟡 12. shadow bind mount 的哈希别交给 shell 处理

把 `$5$...` 这种哈希丢给 `awk -v h="$H"` 生成 shadow，结果会**丢掉 root 行**，
所有密码都校验失败。第一版就是这么翻车的。

**在 C 里读写**才有这个问题：纯 C 没有二次展开。

还要注意：
- 生成源优先用第一次保存的 `/userdisk/ssh/shadow.orig`，且**先检查里面有
  没有 `root:` 行**再当源用，避免「拿坏文件当源」滚雪球。
- 挂载前判重，重复点按钮不要挂两层。
- 停止时 umount 还原（bind mount 不持久，重启自动回原厂口令）。
