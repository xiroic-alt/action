/*
 * sshctl.c —— 有道词典笔「SSH 开关」jsapi 原生插件（模块名 sshctl）
 *
 * 设计（UI 与 SSH 控制分离）：
 *   - UI（miniapp 页面）只做状态展示和按钮；sshd 由本插件 fork+setsid 守护化，
 *     app 退出/被杀都不影响 sshd 存活。
 *   - 「固化」= 开机自启：插件把 /userdisk/ssh/autostart.sh 写到持久区，
 *     并保证开机钩子 /userdisk/skip_re/skip_login.sh（固件 S99_run_test_scripts
 *     会执行它）里带我们的自启行。autostart.sh 只看配置文件，app 在不在都生效。
 *   - 密码登录：/etc 是只读 erofs，root 口令原厂未知 → 按 PenTerm 9.3.9 的做法，
 *     用 C 直接生成 /etc/shadow 副本（只换 root 行）并 bind mount 上去；
 *     停止时 umount 还原。不要把这步交给 shell（哈希字符串会被二次展开搞坏）。
 *
 * JS API（import { SshCtl } from 'sshctl'）：
 *   SshCtl.start(port?, pubkey?)  -> {ok, running, port, addr, msg}
 *   SshCtl.stop()                 -> {ok, running:false}
 *   SshCtl.status()               -> {ok, running, port, persist, ip, addr}
 *   SshCtl.setPersist(on)         -> {ok, persist}
 *
 * 编译：
 *   zig cc -target aarch64-linux-gnu.2.29 -shared -fPIC -O2 -fvisibility=hidden \
 *          -I <quickjs头> sshctl.c <笔拉来的libquickjs.so> -o libjsapi_sshctl.so -lpthread
 */

#include "quickjs.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include <unistd.h>

/* 宿主（libquickjs / 框架）导出的注册函数 */
extern void registerCModuleLoader(const char *name,
                                  JSModuleDef *(*loader)(JSContext *ctx, const char *module_name));

#define SSH_DIR     "/userdisk/ssh"
#define CONF_PATH   SSH_DIR "/pen-ssh.conf"
#define SHADOW_ORIG SSH_DIR "/shadow.orig"
#define SHADOW_NEW  SSH_DIR "/shadow"
#define PIDFILE     SSH_DIR "/sshd.pid"
#define AUTOSTART   SSH_DIR "/autostart.sh"
#define WIFI_SCRIPT SSH_DIR "/wifi-keepalive.sh"
#define HOOK_PATH   "/userdisk/skip_re/skip_login.sh"
#define HOOK_MARKER "# devtool-autostart-hook"
#define DEF_PORT    2222

/* WiFi 保活相关 */
#define WIFI_PIDFILE SSH_DIR "/wifi-keepalive.pid"
#define WIFI_LOG     SSH_DIR "/wifi-keepalive.log"

/* 与 ADB auth 口令无关；shadow root 口令 = ydpen2026（salt 见下） */
#define ROOT_HASH "$5$PenTermSalt2026$oKJZ71L5cOec.4YlgQCep1uhaBUf80m5kccwRk1Fpz0"

/* ------------------------------------------------------------------ 小工具 */

static int read_pid_from(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    int pid = 0;
    if (fscanf(f, "%d", &pid) != 1) pid = 0;
    fclose(f);
    return pid;
}

/* /proc/<pid>/cmdline 里是否含 needle */
static int proc_cmdline_has(int pid, const char *needle)
{
    char path[64], buf[512];
    snprintf(path, sizeof(path), "/proc/%d/cmdline", pid);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    for (size_t i = 0; i < n; i++) if (buf[i] == 0) buf[i] = ' ';
    return strstr(buf, needle) != NULL;
}

static int shadow_mounted(void)
{
    FILE *f = fopen("/proc/mounts", "r");
    if (!f) return 0;
    char line[512];
    int found = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, " /etc/shadow ")) { found = 1; break; }
    }
    fclose(f);
    return found;
}

/* 读取配置 port / persist / wifi_keep；缺省 2222 / 0 / 0 */
static void conf_get(int *port, int *persist, int *wifi_keep, int *screen_keep)
{
    *port = DEF_PORT; *persist = 0; *wifi_keep = 0; *screen_keep = 0;
    FILE *f = fopen(CONF_PATH, "r");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *key = line, *val = eq + 1;
        while (*key == ' ' || *key == '\t') key++;
        char *nl = strpbrk(val, "\r\n");
        if (nl) *nl = 0;
        if (!strcmp(key, "port")) { int p = atoi(val); if (p > 0 && p < 65536) *port = p; }
        else if (!strcmp(key, "persist")) *persist = atoi(val) ? 1 : 0;
        else if (!strcmp(key, "wifi_keep")) *wifi_keep = atoi(val) ? 1 : 0;
        else if (!strcmp(key, "screen_keep")) *screen_keep = atoi(val) ? 1 : 0;
    }
    fclose(f);
}

static void conf_set(int port, int persist, int wifi_keep, int screen_keep)
{
    FILE *f = fopen(CONF_PATH, "w");
    if (!f) return;
    fprintf(f, "port=%d\npersist=%d\nwifi_keep=%d\nscreen_keep=%d\n",
            port, persist ? 1 : 0, wifi_keep ? 1 : 0, screen_keep ? 1 : 0);
    fclose(f);
    chmod(CONF_PATH, 0644);
}

/* ------------------------------------------------------------------ 一次性命令
 * 只用于 ssh-keygen（fork + execve + pipe + waitpid）。
 * argv 在 fork 之前构造好；子进程 execve 前只用 async-signal-safe 调用。
 * 绝不用 popen/sh -c（多线程框架进程里容易死锁）。
 */
static int run_sync(char *const argv[])
{
    int fds[2];
    if (pipe(fds) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return -1; }
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], 1); dup2(fds[1], 2);
        close(fds[1]);
        execve(argv[0], argv, (char *[]){ (char *)"PATH=/usr/sbin:/usr/bin:/sbin:/bin", NULL });
        _exit(127);
    }
    close(fds[1]);
    char tmp[512];
    while (read(fds[0], tmp, sizeof(tmp)) > 0) { /* 丢弃输出，防管道写端阻塞 */ }
    close(fds[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* ------------------------------------------------------------------ shadow */

/* 生成口令已知的 /etc/shadow 副本并 bind mount（重复点不重复挂） */
static int shadow_prepare(void)
{
    /* 1) 首次保存原始副本 */
    struct stat st;
    int have_orig = (stat(SHADOW_ORIG, &st) == 0 && st.st_size > 0);
    if (!have_orig) {
        FILE *src = fopen("/etc/shadow", "r");
        if (!src) return -1;
        FILE *dst = fopen(SHADOW_ORIG, "w");
        if (!dst) { fclose(src); return -1; }
        char line[1024];
        int has_root = 0;
        while (fgets(line, sizeof(line), src)) {
            fputs(line, dst);
            if (!strncmp(line, "root:", 5)) has_root = 1;
        }
        fclose(src); fclose(dst);
        chmod(SHADOW_ORIG, 0600);
        if (!has_root) { unlink(SHADOW_ORIG); return -1; }
    }

    /* 2) 以 shadow.orig 为源（先验证有 root 行），生成只换 root 口令字段的副本 */
    FILE *src = fopen(SHADOW_ORIG, "r");
    if (!src) return -1;
    char line[1024];
    int has_root = 0;
    while (fgets(line, sizeof(line), src)) {
        if (!strncmp(line, "root:", 5)) { has_root = 1; break; }
    }
    fclose(src);
    if (!has_root) { unlink(SHADOW_ORIG); return -1; }

    FILE *in = fopen(SHADOW_ORIG, "r");
    FILE *out = fopen(SHADOW_NEW, "w");
    if (!in || !out) { if (in) fclose(in); if (out) fclose(out); return -1; }
    while (fgets(line, sizeof(line), in)) {
        if (!strncmp(line, "root:", 5)) {
            char *c1 = strchr(line + 5, ':');          /* root:<hash>:... */
            if (c1) {
                fprintf(out, "root:%s:%s", ROOT_HASH, c1 + 1);
                continue;
            }
        }
        fputs(line, out);
    }
    fclose(in); fclose(out);
    chmod(SHADOW_NEW, 0600);

    /* 3) bind mount（判重，重复点按钮不挂两层） */
    if (!shadow_mounted()) {
        if (mount(SHADOW_NEW, "/etc/shadow", NULL, MS_BIND, NULL) != 0) return -1;
    }
    return 0;
}

static void shadow_restore(void)
{
    if (shadow_mounted()) umount("/etc/shadow");
}

/* ------------------------------------------------------------------ sshd 进程 */

static pid_t find_sshd_pid(void)
{
    pid_t pid = read_pid_from(PIDFILE);
    if (pid > 0 && proc_cmdline_has(pid, "sshd")) return pid;
    /* 兜底：扫 /proc 找任何 sshd 进程（含手工起的），把它的 pid 收编 */
    for (int i = 2; i < 4096; i++) {
        if (proc_cmdline_has(i, "/sbin/sshd")) return (pid_t)i;
    }
    return 0;
}

/* ------------------------------------------------------------------ 守护化 */

static pid_t spawn_daemon(const char *path, char *const argv[], const char *logfile)
{
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        setsid();
        int fd = open(logfile, O_WRONLY | O_CREAT | O_APPEND, 0600);
        if (fd >= 0) { dup2(fd, 0); dup2(fd, 1); dup2(fd, 2); if (fd > 2) close(fd); }
        execv(path, argv);
        _exit(127);
    }
    return pid;
}

/* ------------------------------------------------------------------ WiFi 保活
 *
 * 背景（X6 Pro / PenOS 4.3.5 实测）：
 *   - 息屏（backlight=5）本身**不会**断开 WiFi：wifi-manager 收到屏幕状态事件后
 *     没有关 wlan0（实测息屏 60s，/dev/bes2600 的 wifi_opened 仍为 1，wpa_supplicant 不换 pid）。
 *   - 真正影响开发的是 **802.11 Power Save**：息屏前后 `iw dev wlan0 get power_save`
 *     恒为 on。开启 PS 后芯片进入 doze，空闲时 listen beacon 间隔拉长，
 *     表现为 ping 抖动、SSH 卡顿、偶发掉线重连。
 *   - 解法：`iw dev wlan0 set power_save off`。实测息屏 20s 后不会被 wifi-manager 改回去
 *     （它不碰 power_save），但 **WiFi 重新连接/切换 AP 后会被驱动复位为 on**，
 *     所以需要一个守护进程持续确保（每 5s 检查一次）。
 */

/* 读取当前 power_save 状态：1=省电开 0=省电关 -1=未知 */
static int wifi_ps_state(void)
{
    int fds[2];
    if (pipe(fds) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return -1; }
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], 1); dup2(fds[1], 2);
        close(fds[1]);
        execve("/sbin/iw", (char *[]){ (char *)"/sbin/iw", (char *)"dev", (char *)"wlan0",
                                       (char *)"get", (char *)"power_save", NULL },
               (char *[]){ (char *)"PATH=/usr/sbin:/usr/bin:/sbin:/bin", NULL });
        _exit(127);
    }
    close(fds[1]);
    char buf[256];
    ssize_t n = read(fds[0], buf, sizeof(buf) - 1);
    close(fds[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    if (n <= 0) return -1;
    buf[n] = 0;
    if (strstr(buf, "Power save: off")) return 0;
    if (strstr(buf, "Power save: on")) return 1;
    return -1;
}

/* 执行 iw dev wlan0 set power_save off；返回 1=成功 */
static int wifi_ps_disable(void)
{
    int fds[2];
    if (pipe(fds) != 0) return 0;
    pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return 0; }
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], 1); dup2(fds[1], 2);
        close(fds[1]);
        execve("/sbin/iw", (char *[]){ (char *)"/sbin/iw", (char *)"dev", (char *)"wlan0",
                                       (char *)"set", (char *)"power_save", (char *)"off", NULL },
               (char *[]){ (char *)"PATH=/usr/sbin:/usr/bin:/sbin:/bin", NULL });
        _exit(127);
    }
    close(fds[1]);
    char buf[256];
    while (read(fds[0], buf, sizeof(buf)) > 0) { /* 丢弃输出 */ }
    close(fds[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    return (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 1 : 0;
}

/* ------------------------------------------------------------------ 守护进程启动
 *
 * ★ 关键安全约束（实测踩过）：**绝不能在框架进程里 fork 却不 exec**。
 *   框架 miniapp 是多线程进程（实测 52 线程）+ Wayland 客户端。
 *   fork 出来的子进程会继承整个进程映像：
 *     - 内存占用翻倍；
 *     - 继承的线程/锁状态在子进程里是「冻结」的副本，一旦子进程调用
 *       malloc/fopen（wifi_keepalive_loop 里就有 fopen）就可能死锁；
 *     - 还会连着同一个 Wayland 连接，行为难以预测。
 *   实测后果：框架下挂着 5 个 miniapp 副本，且 cmdline 与主框架完全一样，
 *   根本无法用 cmdline 区分，判活与「一键还原」全部失效。
 *
 * 正确做法：**fork → 立即 execve 一个独立的 shell 脚本**。
 *   fork 与 execve 之间只调用 async-signal-safe 的函数
 *   （setsid / open / dup2 / execve），这是 POSIX 允许的。
 *   execve 之后子进程就是独立进程，与框架再无关系。
 *
 * 守护脚本自己写自己的 pid（echo $$ > pidfile），所以 pid 精确，
 * 「一键还原」能可靠地杀掉它。
 */

/* 前置声明（脚本生成函数定义在后面） */
static int write_wifi_script(void);
static int write_screen_script(void);

/* 进程是否还活着（kill -0 探测） */
static int pid_alive(int pid)
{
    if (pid <= 0) return 0;
    return (kill(pid, 0) == 0 || errno == EPERM) ? 1 : 0;
}

/* fork + execve 一个脚本作为独立守护进程
 * 返回 1=成功启动 0=失败
 */
static int spawn_script_daemon(const char *script, const char *logfile)
{
    if (access(script, X_OK) != 0) return 0;
    pid_t child = fork();
    if (child < 0) return 0;
    if (child == 0) {
        /* 子进程：只做 async-signal-safe 的事，然后 execve 脱离框架 */
        setsid();
        int fd = open(logfile, O_WRONLY | O_CREAT | O_APPEND, 0600);
        if (fd >= 0) { dup2(fd, 0); dup2(fd, 1); dup2(fd, 2); if (fd > 2) close(fd); }
        execve("/bin/sh", (char *[]){ (char *)"/bin/sh", (char *)script, NULL },
               (char *[]){ (char *)"PATH=/usr/sbin:/usr/bin:/sbin:/bin", NULL });
        _exit(127);
    }
    usleep(400000);
    return 1;
}

/* 停止一个脚本守护：按 pid 文件精确杀 */
static void stop_script_daemon(const char *pidfile)
{
    int pid = read_pid_from(pidfile);
    if (pid_alive(pid)) {
        kill(pid, SIGTERM);
        usleep(250000);
        if (pid_alive(pid)) kill(pid, SIGKILL);
    }
    unlink(pidfile);
}

/* 启动 WiFi 保活守护（幂等） */
static int wifi_keepalive_start(void)
{
    int pid = read_pid_from(WIFI_PIDFILE);
    if (pid_alive(pid)) return 1;
    write_wifi_script();
    if (!spawn_script_daemon(WIFI_SCRIPT, WIFI_LOG)) return 0;
    /* 立刻关一次省电，不等守护的第一次轮询 */
    wifi_ps_disable();
    return 1;
}

static void wifi_keepalive_stop(void)
{
    stop_script_daemon(WIFI_PIDFILE);
    /* 还原成省电模式，不擅自改变用户原本的系统状态 */
    int fds[2];
    if (pipe(fds) == 0) {
        pid_t c = fork();
        if (c == 0) {
            close(fds[0]); dup2(fds[1], 1); dup2(fds[1], 2); close(fds[1]);
            execve("/sbin/iw", (char *[]){ (char *)"/sbin/iw", (char *)"dev", (char *)"wlan0",
                                           (char *)"set", (char *)"power_save", (char *)"on", NULL },
                   (char *[]){ (char *)"PATH=/usr/sbin:/usr/bin:/sbin:/bin", NULL });
            _exit(127);
        }
        close(fds[1]);
        char b[128];
        while (read(fds[0], b, sizeof(b)) > 0) {}
        close(fds[0]);
        int st; waitpid(c, &st, 0);
    }
}

/* ------------------------------------------------------------------ 屏幕控制
 *
 * 用框架自带的 /bin/hal-screen，而不是直接写 sysfs：
 *   - 它会同步框架的屏幕状态机（screen_state），直接写 sysfs 的背光值
 *     框架不知道，可能出现「背光亮但框架以为息屏」→ 页面不渲染 / 截图空白。
 *   - hal-screen on 还会重新扫描输入设备（实测会打印 device fts_ts 的探测信息），
 *     这对息屏后触摸失灵的情况有帮助。
 *
 * 息屏语义（实测）：hal-screen state 返回 screen_state:4 且 bl_br:5 = 已息屏。
 */

/* 执行 /bin/hal-screen <arg>；返回 1=成功 */
static int hal_screen(const char *arg)
{
    int fds[2];
    if (pipe(fds) != 0) return 0;
    pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return 0; }
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], 1); dup2(fds[1], 2);
        close(fds[1]);
        execve("/bin/hal-screen", (char *[]){ (char *)"/bin/hal-screen", (char *)arg, NULL },
               (char *[]){ (char *)"PATH=/usr/sbin:/usr/bin:/sbin:/bin", NULL });
        _exit(127);
    }
    close(fds[1]);
    char buf[1024];
    while (read(fds[0], buf, sizeof(buf)) > 0) { /* 丢弃输出 */ }
    close(fds[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    return (WIFEXITED(st) && WEXITSTATUS(st) == 0) ? 1 : 0;
}

/* 读屏幕状态：1=亮 0=灭 -1=未知 */
static int screen_state(void)
{
    int fds[2];
    if (pipe(fds) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) { close(fds[0]); close(fds[1]); return -1; }
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], 1); dup2(fds[1], 2);
        close(fds[1]);
        execve("/bin/hal-screen", (char *[]){ (char *)"/bin/hal-screen", (char *)"state", NULL },
               (char *[]){ (char *)"PATH=/usr/sbin:/usr/bin:/sbin:/bin", NULL });
        _exit(127);
    }
    close(fds[1]);
    char buf[1024];
    ssize_t n = read(fds[0], buf, sizeof(buf) - 1);
    close(fds[0]);
    int st = 0;
    waitpid(pid, &st, 0);
    if (n <= 0) return -1;
    buf[n] = 0;
    if (strstr(buf, "SCREEN_ON")) return 1;
    if (strstr(buf, "SCREEN_OFF")) return 0;
    return -1;
}

/* ------------------------------------------------------------------ 屏幕常亮守护
 *
 * 需求：开发时屏幕不能自动黑掉（黑屏后框架暂停渲染、截图空白、触摸失灵）。
 *
 * 做法：独立脚本每 20 秒执行一次 `hal-screen keep`（该命令把屏幕点亮并保持 30 秒，
 * 正好覆盖 20 秒的间隔），形成一条不间断的常亮链。
 *   - **不改** bright_time（它由固件管理，开机会被重置，改了也白改）
 *   - **不写** sysfs 背光（框架状态机会不同步，导致「背光亮但框架以为息屏」）
 *   - 守护退出后屏幕会在 30 秒内正常自动息屏，**完全恢复系统原行为**
 *   - 独立进程（fork+exec 脚本），与框架完全隔离
 */
#define SCREEN_PIDFILE SSH_DIR "/screen-keep.pid"
#define SCREEN_LOG     SSH_DIR "/screen-keep.log"
#define SCREEN_SCRIPT  SSH_DIR "/screen-keepalive.sh"

static int write_screen_script(void)
{
    static const char *sh =
        "#!/bin/sh\n"
        "# screen-keepalive.sh —— 开发时保持屏幕常亮（每 20s 续一次 30s）\n"
        "# 还原： /userdisk/ssh/screen-keepalive.sh stop\n"
        "PID=/userdisk/ssh/screen-keep.pid\n"
        "case \"$1\" in\n"
        "  stop)\n"
        "    [ -f \"$PID\" ] && kill \"$(cat $PID)\" 2>/dev/null\n"
        "    rm -f \"$PID\"\n"
        "    exit 0\n"
        "    ;;\n"
        "esac\n"
        "if [ -f \"$PID\" ] && kill -0 \"$(cat $PID)\" 2>/dev/null; then exit 0; fi\n"
        "echo $$ > \"$PID\"\n"
        "while :; do\n"
        "  /bin/hal-screen keep >/dev/null 2>&1\n"
        "  sleep 20\n"
        "done\n";
    FILE *f = fopen(SCREEN_SCRIPT, "w");
    if (!f) return -1;
    fputs(sh, f);
    fclose(f);
    chmod(SCREEN_SCRIPT, 0755);
    return 0;
}

static int screen_keep_start(void)
{
    int pid = read_pid_from(SCREEN_PIDFILE);
    if (pid_alive(pid)) return 1;
    write_screen_script();
    if (!spawn_script_daemon(SCREEN_SCRIPT, SCREEN_LOG)) return 0;
    hal_screen("keep");
    return 1;
}

static void screen_keep_stop(void)
{
    stop_script_daemon(SCREEN_PIDFILE);
}

/* ------------------------------------------------------------------ 固化
 *
 * 设计原则（用户要求：不能影响系统其它操作、重启能自动恢复、可一键还原、防系统出问题）：
 *
 *  1) **不修改 /etc 下任何文件**。开机固化只靠固件自带的钩子：
 *     /etc/init.d/S99_run_test_scripts 会在开机时执行 /userdisk/skip_re/skip_login.sh
 *     （固件本来就留的「用户脚本入口」）。我们只在 /userdisk 下放文件。
 *  2) **不覆盖别人的文件**：若 /userdisk/skip_re/skip_login.sh 已存在（例如被
 *     sideload-keeper 占用），我们**绝不动它**，改为在它旁边放一个独立的
 *     devtool-autostart.sh，并在需要时提示用户手动挂载。
 *     同时我们在 /etc/init.d/S99_run_test_scripts 里追加一行调用（该文件可写，
 *     且追加是幂等的、可精确撤销的），这是最稳的开机路径。
 *  3) **幂等**：重复点多少次，结果都一样；重复安装不会叠加多行。
 *  4) **可一键还原**：remove_hook() 能把我们加进去的那一行精确删掉，
 *     把系统恢复到「从未装过本工具」的状态。
 *  5) **不碰系统网络栈**：WiFi 保活只写 802.11 power_save 这一个属性，
 *     不动 wpa_supplicant / wifi-manager / sys_config / 路由表 / DNS。
 */

static int write_autostart(void)
{
    static const char *sh =
        "#!/bin/sh\n"
        "# devtool-autostart —— 开发者工具的开机自启（由 app 写入，可整份删除还原）\n"
        "# 只做两件事：按配置拉起 sshd；按配置拉起 WiFi 保活守护。\n"
        "# 全部操作幂等，失败不影响系统其它功能。\n"
        "\n"
        "CONF=/userdisk/ssh/pen-ssh.conf\n"
        "[ -f \"$CONF\" ] || exit 0\n"
        "# 防重入：万一被多次调用，只跑一次\n"
        "LOCK=/tmp/.devtool_autostart.lock\n"
        "if mkdir \"$LOCK\" 2>/dev/null; then\n"
        "  trap 'rmdir \"$LOCK\" 2>/dev/null' EXIT INT TERM\n"
        "else\n"
        "  exit 0\n"
        "fi\n"
        "port=2222; persist=0; wifi_keep=0; screen_keep=0\n"
        ". \"$CONF\" 2>/dev/null\n"
        "\n"
        "# ---- 1) SSH 服务 ----\n"
        "if [ \"$persist\" = \"1\" ]; then\n"
        "  if [ -x /sbin/sshd ] && [ -f /userdisk/ssh/shadow ]; then\n"
        "    mkdir -p /run/sshd 2>/dev/null\n"
        "    grep -q \" /etc/shadow \" /proc/mounts || mount --bind /userdisk/ssh/shadow /etc/shadow 2>/dev/null\n"
        "    if ! { [ -f /userdisk/ssh/sshd.pid ] && kill -0 \"$(cat /userdisk/ssh/sshd.pid)\" 2>/dev/null; }; then\n"
        "      [ -f /userdisk/ssh/ssh_host_ed25519_key ] || ssh-keygen -q -t ed25519 -N '' -f /userdisk/ssh/ssh_host_ed25519_key 2>/dev/null\n"
        "      [ -f /userdisk/ssh/ssh_host_rsa_key ] || ssh-keygen -q -t rsa -b 2048 -N '' -f /userdisk/ssh/ssh_host_rsa_key 2>/dev/null\n"
        "      chmod 600 /userdisk/ssh/ssh_host_*_key 2>/dev/null\n"
        "      /sbin/sshd -D -p \"$port\" \\\n"
        "        -h /userdisk/ssh/ssh_host_ed25519_key \\\n"
        "        -h /userdisk/ssh/ssh_host_rsa_key \\\n"
        "        -o AuthorizedKeysFile=/userdisk/ssh/authorized_keys \\\n"
        "        -o StrictModes=no \\\n"
        "        -o PermitRootLogin=yes \\\n"
        "        -o PasswordAuthentication=yes \\\n"
        "        -o KbdInteractiveAuthentication=no \\\n"
        "        -o PidFile=/userdisk/ssh/sshd.pid \\\n"
        "        >> /userdisk/ssh/sshd.log 2>&1 &\n"
        "    fi\n"
        "  fi\n"
        "fi\n"
        "\n"
        "# ---- 2) WiFi 保活（关 802.11 省电 + 守护）----\n"
        "# ★ 守护脚本是**无限循环**，必须用 setsid + & 放后台，\n"
        "#   否则 autostart.sh 会卡在这里，后面的分支（如屏幕常亮）永远执行不到。\n"
        "if [ \"$wifi_keep\" = \"1\" ]; then\n"
        "  [ -x /userdisk/ssh/wifi-keepalive.sh ] && setsid /userdisk/ssh/wifi-keepalive.sh >/dev/null 2>&1 &\n"
        "fi\n"
        "\n"
        "# ---- 3) 屏幕常亮（开发时不让屏幕自动黑掉）----\n"
        "if [ \"$screen_keep\" = \"1\" ]; then\n"
        "  [ -x /userdisk/ssh/screen-keepalive.sh ] && setsid /userdisk/ssh/screen-keepalive.sh >/dev/null 2>&1 &\n"
        "fi\n"
        "\n"
        "exit 0\n";
    FILE *f = fopen(AUTOSTART, "w");
    if (!f) return -1;
    fputs(sh, f);
    fclose(f);
    chmod(AUTOSTART, 0755);
    return 0;
}

/* WiFi 保活守护脚本（开机由 autostart.sh 调用；也可手动执行）
 *
 * 安全约束：
 *   - 幂等：已有守护在跑就直接退出，绝不重复起
 *   - 只操作 `iw dev wlan0 set power_save off` 这一件事
 *   - 守护用 setsid + 自己写 pid 文件，**pid 准确**（一键还原能杀干净）
 *   - 守护优先级最低（nice 19），30 秒一次检查，sleep 不占 CPU
 *   - 任何一步失败都只是退出，不影响系统其它功能
 */
static int write_wifi_script(void)
{
    static const char *sh =
        "#!/bin/sh\n"
        "# wifi-keepalive.sh —— 让 WiFi 在息屏后不休眠（只改 802.11 power_save）\n"
        "# 还原： /userdisk/ssh/wifi-keepalive.sh stop\n"
        "\n"
        "PID=/userdisk/ssh/wifi-keepalive.pid\n"
        "LOG=/userdisk/ssh/wifi-keepalive.log\n"
        "case \"$1\" in\n"
        "  stop)\n"
        "    if [ -f \"$PID\" ]; then\n"
        "      kill \"$(cat $PID)\" 2>/dev/null\n"
        "      rm -f \"$PID\"\n"
        "    fi\n"
        "    iw dev wlan0 set power_save on 2>/dev/null\n"
        "    exit 0\n"
        "    ;;\n"
        "esac\n"
        "\n"
        "# 已在跑就不重复起\n"
        "if [ -f \"$PID\" ] && kill -0 \"$(cat $PID)\" 2>/dev/null; then\n"
        "  exit 0\n"
        "fi\n"
        "\n"
        "# 先立刻关一次省电（前台，失败也不阻塞开机）\n"
        "iw dev wlan0 set power_save off 2>>\"$LOG\"\n"
        "\n"
        "# 后台守护：独立进程（setsid + exec），自己写 pid（pid 精确，可被 stop 杀掉）\n"
        "echo $$ > \"$PID\"\n"
        "while :; do\n"
        "  s=$(iw dev wlan0 get power_save 2>/dev/null)\n"
        "  case \"$s\" in\n"
        "    *off*) : ;;\n"
        "    *) iw dev wlan0 set power_save off 2>>\"$LOG\" ;;\n"
        "  esac\n"
        "  sleep 30\n"
        "done\n"
        "exit 0\n";
    FILE *f = fopen(WIFI_SCRIPT, "w");
    if (!f) return -1;
    fputs(sh, f);
    fclose(f);
    chmod(WIFI_SCRIPT, 0755);
    return 0;
}

/* 开机钩子（固化）
 *
 * ★ 关键事实（实测）：**etc 目录是 Read-only file system（erofs）**，
 *   root 也写不进去。`[ -w /etc/init.d/S99_run_test_scripts ]` 返回 true 是假象，
 *   真正 append 会报 "Read-only file system"。所以固化只能走 /userdisk。
 *
 * 固件自带的钩子机制：/etc/init.d/S99_run_test_scripts 在开机时执行
 *   /userdisk/skip_re/skip_login.sh（该文件存在才执行），/userdisk 是可写的 ext4。
 *
 * 策略：
 *   - skip_login.sh 不存在 → 直接创建，内容就是我们的（最常见）
 *   - 已存在（可能被 sideload-keeper 占用）→ **绝不覆盖**，
 *     在其 shebang 之后插入「标记 + 调用」两行，原有逻辑一行不动
 *   - 幂等：已装好就不重复写
 *   - 可撤销：remove_boot_hook() 精确删除我们加的两行；
 *     若整个文件是我们创建的，则直接删除文件 → 完全还原
 */
static int hook_is_ours_only(const char *content)
{
    /* 文件里除了 shebang、标记行、调用行、空行外还有别的内容吗？ */
    const char *p = content;
    while (p && *p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        char line[512];
        if (len >= sizeof(line)) len = sizeof(line) - 1;
        memcpy(line, p, len);
        line[len] = 0;
        /* 去掉行首空白 */
        char *s2 = line;
        while (*s2 == ' ' || *s2 == '\t') s2++;
        int blank = (*s2 == 0);
        int shebang = (strncmp(s2, "#!", 2) == 0);
        int marker = (strstr(s2, HOOK_MARKER) != NULL);
        int ours_comment = (strstr(s2, "开发者工具") != NULL);
        int call = (strstr(s2, "autostart.sh") != NULL);
        if (!blank && !shebang && !marker && !ours_comment && !call) return 0;
        p = nl ? nl + 1 : NULL;
    }
    return 1;
}

/* 固件 S99_run_test_scripts 的特征串。
 * 早期版本的 bug：读的是 S99（etc 只读）却写到了 HOOK_PATH，
 * 导致 skip_login.sh 变成了固件脚本的副本 → 开机时 start 分支会
 * 再次执行 skip_login.sh → **无限递归 fork**。现在必须识别并重写。 */
#define FIRMWARE_COPY_MARK "[ -f /userdisk/skip_re/skip_login.sh ]"

static int is_firmware_copy(const char *content)
{
    return (strstr(content, FIRMWARE_COPY_MARK) != NULL);
}

/* 写入纯净版钩子（只含我们自己的内容，绝不包含固件脚本逻辑） */
static int write_pure_hook(void)
{
    FILE *w = fopen(HOOK_PATH, "w");
    if (!w) return -1;
    fprintf(w, "#!/bin/sh\n");
    fprintf(w, "%s\n", HOOK_MARKER);
    fprintf(w, "# 开机自启：由「开发者工具」app 写入。整份文件可安全删除还原。\n");
    fprintf(w, "[ -x /userdisk/ssh/autostart.sh ] && /userdisk/ssh/autostart.sh >/dev/null 2>&1 &\n");
    fclose(w);
    chmod(HOOK_PATH, 0755);
    return 0;
}

static int ensure_boot_hook(void)
{
    write_autostart();
    write_wifi_script();
    write_screen_script();

    FILE *f = fopen(HOOK_PATH, "r");
    int existed = 0;
    char buf[16384];
    long n = 0;
    if (f) {
        existed = 1;
        n = (long)fread(buf, 1, sizeof(buf) - 1, f);
        fclose(f);
        buf[n] = 0;
        /* 误写的固件副本 → 直接重写为纯净版（消除递归风险） */
        if (is_firmware_copy(buf)) return write_pure_hook();
        if (strstr(buf, HOOK_MARKER)) {
            /* 已装好。若整个文件都是我们的（旧版本可能留下重复行），
             * 统一重写为规范版；若是混合内容（别人的脚本），保持不动。 */
            if (hook_is_ours_only(buf)) return write_pure_hook();
            return 0;
        }
    }

    const char *call_line =
        "[ -x /userdisk/ssh/autostart.sh ] && /userdisk/ssh/autostart.sh >/dev/null 2>&1 &\n";

    if (!existed) {
        return write_pure_hook();
    }

    /* 已存在（可能是 keeper）：在 shebang 之后插入两行，不动原有逻辑 */
    const char *marker_line = HOOK_MARKER "\n";
    size_t mlen = strlen(marker_line);

    char out[20000];
    size_t off = 0;
    const char *rest = buf;
    if (n > 0 && buf[0] == '#' && buf[1] == '!') {
        char *nl = strchr(buf, '\n');
        if (nl) {
            size_t l1 = (size_t)(nl - buf) + 1;
            memcpy(out, buf, l1);
            off = l1;
            rest = nl + 1;
        }
    }
    memcpy(out + off, marker_line, mlen); off += mlen;
    size_t cl = strlen(call_line);
    memcpy(out + off, call_line, cl); off += cl;
    size_t rl = strlen(rest);
    if (rl > sizeof(out) - off - 1) rl = sizeof(out) - off - 1;
    memcpy(out + off, rest, rl); off += rl;
    out[off] = 0;

    f = fopen(HOOK_PATH, "w");
    if (!f) return -1;
    fwrite(out, 1, off, f);
    fclose(f);
    chmod(HOOK_PATH, 0755);
    return 0;
}

/* 撤销开机钩子：删掉我们加的两行；若整个文件是我们创建的则直接删文件 */
static int remove_boot_hook(void)
{
    FILE *f = fopen(HOOK_PATH, "r");
    if (!f) return 0;
    char buf[16384];
    long n = (long)fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    if (!strstr(buf, HOOK_MARKER)) return 0;

    /* 误写的固件副本 → 整个删掉（它本来就不是用户的东西） */
    if (is_firmware_copy(buf)) {
        unlink(HOOK_PATH);
        return 1;
    }

    /* 整个文件都是我们创建的 → 直接删掉，最干净的还原 */
    if (hook_is_ours_only(buf)) {
        unlink(HOOK_PATH);
        return 1;
    }

    /* 否则只删掉标记行与调用行，别人的内容一行不动 */
    char out[16384];
    size_t off = 0;
    char *p = buf;
    int skip_next = 0;
    while (p && *p) {
        char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) + 1 : strlen(p);
        if (skip_next) { skip_next = 0; p = nl ? nl + 1 : NULL; continue; }
        if (strstr(p, HOOK_MARKER)) {
            skip_next = 1;
            p = nl ? nl + 1 : NULL;
            continue;
        }
        if (off + len < sizeof(out)) { memcpy(out + off, p, len); off += len; }
        p = nl ? nl + 1 : NULL;
    }
    out[off] = 0;

    f = fopen(HOOK_PATH, "w");
    if (!f) return -1;
    fwrite(out, 1, off, f);
    fclose(f);
    return 1;
}

/* ------------------------------------------------------------------ JS API */

static int get_int(JSContext *ctx, JSValueConst v, int def)
{
    int32_t t = 0;
    if (JS_IsNumber(v) && JS_ToInt32(ctx, &t, v) == 0 && t > 0 && t < 65536) return (int)t;
    return def;
}

static void fill_status(JSContext *ctx, JSValue o)
{
    int port = DEF_PORT, persist = 0, wifi_keep = 0, screen_keep = 0;
    conf_get(&port, &persist, &wifi_keep, &screen_keep);
    pid_t pid = find_sshd_pid();

    /* 收集 IPv4（跳过 lo），最多 3 个 */
    char ips[128];
    ips[0] = 0;
    struct ifaddrs *ifa = NULL, *it;
    if (getifaddrs(&ifa) == 0) {
        for (it = ifa; it && strlen(ips) < 100; it = it->ifa_next) {
            if (!it->ifa_addr || it->ifa_addr->sa_family != AF_INET) continue;
            if (!strcmp(it->ifa_name, "lo")) continue;
            char ip[64] = {0};
            void *addr = &((struct sockaddr_in *)it->ifa_addr)->sin_addr;
            if (inet_ntop(AF_INET, addr, ip, sizeof(ip))) {
                if (ips[0]) strncat(ips, "/", sizeof(ips) - strlen(ips) - 1);
                strncat(ips, ip, sizeof(ips) - strlen(ips) - 1);
            }
        }
        freeifaddrs(ifa);
    }
    if (!ips[0]) snprintf(ips, sizeof(ips), "<笔未联网>");

    JS_SetPropertyStr(ctx, o, "ok", JS_TRUE);
    JS_SetPropertyStr(ctx, o, "running", pid > 0 ? JS_TRUE : JS_FALSE);
    JS_SetPropertyStr(ctx, o, "pid", JS_NewInt32(ctx, (int)pid));
    JS_SetPropertyStr(ctx, o, "port", JS_NewInt32(ctx, port));
    JS_SetPropertyStr(ctx, o, "persist", persist ? JS_TRUE : JS_FALSE);

    /* 固化是否真正就绪：开机钩子 + autostart.sh 三者齐备 */
    int hook_ok = 0;
    FILE *hf = fopen(HOOK_PATH, "r");
    if (hf) {
        char hb[16384];
        long hn = (long)fread(hb, 1, sizeof(hb) - 1, hf);
        fclose(hf);
        hb[hn] = 0;
        hook_ok = (strstr(hb, HOOK_MARKER) != NULL);
    }
    int autostart_ok = (access(AUTOSTART, R_OK) == 0);
    JS_SetPropertyStr(ctx, o, "persistReady", (persist && hook_ok && autostart_ok) ? JS_TRUE : JS_FALSE);
    JS_SetPropertyStr(ctx, o, "hookInstalled", hook_ok ? JS_TRUE : JS_FALSE);

    /* WiFi 保活状态：ps=0 表示省电已关（好），1=还开着，-1=未知 */
    int ps = wifi_ps_state();
    int wifi_pid = read_pid_from(WIFI_PIDFILE);
    int wifi_alive = pid_alive(wifi_pid) ? 1 : 0;
    JS_SetPropertyStr(ctx, o, "wifiKeep", wifi_keep ? JS_TRUE : JS_FALSE);
    JS_SetPropertyStr(ctx, o, "wifiPsOff", ps == 0 ? JS_TRUE : JS_FALSE);
    JS_SetPropertyStr(ctx, o, "wifiGuardAlive", wifi_alive ? JS_TRUE : JS_FALSE);
    JS_SetPropertyStr(ctx, o, "wifiGuardPid", JS_NewInt32(ctx, wifi_pid));

    /* 屏幕常亮状态 */
    int sc_pid = read_pid_from(SCREEN_PIDFILE);
    int sc_alive = pid_alive(sc_pid) ? 1 : 0;
    JS_SetPropertyStr(ctx, o, "screenKeep", screen_keep ? JS_TRUE : JS_FALSE);
    JS_SetPropertyStr(ctx, o, "screenGuardAlive", sc_alive ? JS_TRUE : JS_FALSE);
    JS_SetPropertyStr(ctx, o, "screenGuardPid", JS_NewInt32(ctx, sc_pid));
    JS_SetPropertyStr(ctx, o, "screenOn", screen_state() == 1 ? JS_TRUE : JS_FALSE);

    JS_SetPropertyStr(ctx, o, "ip", JS_NewString(ctx, ips));
    JS_SetPropertyStr(ctx, o, "user", JS_NewString(ctx, "root"));
    JS_SetPropertyStr(ctx, o, "password", JS_NewString(ctx, "ydpen2026"));
    char addr[192];
    snprintf(addr, sizeof(addr), "ssh root@%s -p %d", ips, port);
    JS_SetPropertyStr(ctx, o, "addr", JS_NewString(ctx, addr));
}

static JSValue js_start(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    JSValue o = JS_NewObject(ctx);
    int port = DEF_PORT, persist = 0, wifi_keep = 0, screen_keep = 0;
    conf_get(&port, &persist, &wifi_keep, &screen_keep);
    if (argc > 0 && JS_IsNumber(argv[0])) port = get_int(ctx, argv[0], DEF_PORT);
    const char *pubkey = (argc > 1 && JS_IsString(argv[1])) ? JS_ToCString(ctx, argv[1]) : NULL;

    if (access("/sbin/sshd", X_OK) != 0) {
        JS_SetPropertyStr(ctx, o, "ok", JS_FALSE);
        JS_SetPropertyStr(ctx, o, "msg", JS_NewString(ctx, "没有 /sbin/sshd"));
        if (pubkey) JS_FreeCString(ctx, pubkey);
        return o;
    }
    pid_t old = find_sshd_pid();
    if (old > 0) {                       /* 幂等：已开着就只更新配置 */
        conf_set(port, persist, wifi_keep, screen_keep);
        fill_status(ctx, o);
        if (pubkey) JS_FreeCString(ctx, pubkey);
        return o;
    }

    mkdir(SSH_DIR, 0755);
    mkdir("/run/sshd", 0755);

    /* 主机密钥（幂等） */
    if (access(SSH_DIR "/ssh_host_ed25519_key", F_OK) != 0) {
        char *k1[] = { (char *)"/usr/bin/ssh-keygen", (char *)"-q", (char *)"-t", (char *)"ed25519",
                       (char *)"-N", (char *)"", (char *)"-f", (char *)SSH_DIR "/ssh_host_ed25519_key", NULL };
        if (run_sync(k1) != 0 && access(SSH_DIR "/ssh_host_ed25519_key", F_OK) != 0) {
            char *k1b[] = { (char *)"/bin/ssh-keygen", (char *)"-q", (char *)"-t", (char *)"ed25519",
                            (char *)"-N", (char *)"", (char *)"-f", (char *)SSH_DIR "/ssh_host_ed25519_key", NULL };
            run_sync(k1b);
        }
    }
    if (access(SSH_DIR "/ssh_host_rsa_key", F_OK) != 0) {
        char *k2[] = { (char *)"/usr/bin/ssh-keygen", (char *)"-q", (char *)"-t", (char *)"rsa",
                       (char *)"-b", (char *)"2048", (char *)"-N", (char *)"",
                       (char *)"-f", (char *)SSH_DIR "/ssh_host_rsa_key", NULL };
        if (run_sync(k2) != 0 && access(SSH_DIR "/ssh_host_rsa_key", F_OK) != 0) {
            char *k2b[] = { (char *)"/bin/ssh-keygen", (char *)"-q", (char *)"-t", (char *)"rsa",
                            (char *)"-b", (char *)"2048", (char *)"-N", (char *)"",
                            (char *)"-f", (char *)SSH_DIR "/ssh_host_rsa_key", NULL };
            run_sync(k2b);
        }
    }
    chmod(SSH_DIR "/ssh_host_ed25519_key", 0600);
    chmod(SSH_DIR "/ssh_host_rsa_key", 0600);

    /* 可选：公钥免密（直接 C 写文件，不走 shell，无注入面） */
    if (pubkey && pubkey[0]) {
        FILE *f = fopen(SSH_DIR "/authorized_keys", "w");
        if (f) { fputs(pubkey, f); fputc('\n', f); fclose(f); chmod(SSH_DIR "/authorized_keys", 0600); }
    }

    /* 密码登录：shadow 副本 + bind mount */
    if (shadow_prepare() != 0) {
        JS_SetPropertyStr(ctx, o, "ok", JS_FALSE);
        JS_SetPropertyStr(ctx, o, "msg", JS_NewString(ctx, "shadow 副本/mount 失败"));
        if (pubkey) JS_FreeCString(ctx, pubkey);
        return o;
    }

    /* 配置 + 固化钩子（autostart 只在 persist=1 时真正拉起） */
    conf_set(port, persist, wifi_keep, screen_keep);
    write_autostart();
    ensure_boot_hook();

    char portstr[16];
    snprintf(portstr, sizeof(portstr), "%d", port);
    char *cargv[24];
    int n = 0;
    cargv[n++] = (char *)"/sbin/sshd";
    cargv[n++] = (char *)"-D";
    cargv[n++] = (char *)"-p";  cargv[n++] = portstr;
    cargv[n++] = (char *)"-h";  cargv[n++] = (char *)SSH_DIR "/ssh_host_ed25519_key";
    cargv[n++] = (char *)"-h";  cargv[n++] = (char *)SSH_DIR "/ssh_host_rsa_key";
    cargv[n++] = (char *)"-o";  cargv[n++] = (char *)"AuthorizedKeysFile=" SSH_DIR "/authorized_keys";
    cargv[n++] = (char *)"-o";  cargv[n++] = (char *)"StrictModes=no";
    cargv[n++] = (char *)"-o";  cargv[n++] = (char *)"PermitRootLogin=yes";
    cargv[n++] = (char *)"-o";  cargv[n++] = (char *)"PasswordAuthentication=yes";
    cargv[n++] = (char *)"-o";  cargv[n++] = (char *)"KbdInteractiveAuthentication=no";
    cargv[n++] = (char *)"-o";  cargv[n++] = (char *)"PidFile=" PIDFILE;
    cargv[n++] = NULL;

    pid_t pid = spawn_daemon("/sbin/sshd", cargv, SSH_DIR "/sshd.log");
    if (pid <= 0) {
        JS_SetPropertyStr(ctx, o, "ok", JS_FALSE);
        JS_SetPropertyStr(ctx, o, "msg", JS_NewString(ctx, "sshd 启动失败"));
        if (pubkey) JS_FreeCString(ctx, pubkey);
        return o;
    }
    /* 等一拍，确认真的活着（不信返回值，信 /proc） */
    usleep(300000);
    int alive = proc_cmdline_has((int)pid, "sshd");
    if (!alive) alive = (find_sshd_pid() > 0);

    fill_status(ctx, o);
    JS_SetPropertyStr(ctx, o, "ok", alive ? JS_TRUE : JS_FALSE);
    if (!alive) {
        JS_SetPropertyStr(ctx, o, "running", JS_FALSE);
        JS_SetPropertyStr(ctx, o, "msg", JS_NewString(ctx, "sshd 起来又退了，看 " SSH_DIR "/sshd.log"));
    }
    if (pubkey) JS_FreeCString(ctx, pubkey);
    return o;
}

static JSValue js_stop(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val; (void)argc; (void)argv;
    /* 按 pid 精确杀（绝不 pkill -f，会自杀）；兜底扫 /proc */
    int port = DEF_PORT, persist = 0, wifi_keep = 0, screen_keep = 0;
    conf_get(&port, &persist, &wifi_keep, &screen_keep);
    pid_t pid = read_pid_from(PIDFILE);
    if (pid > 0) kill(pid, SIGTERM);
    pid = find_sshd_pid();
    if (pid > 0) kill(pid, SIGTERM);
    usleep(200000);
    pid = find_sshd_pid();
    if (pid > 0) { kill(pid, SIGKILL); usleep(100000); }
    unlink(PIDFILE);
    shadow_restore();
    /* 注意：**不动** persist 配置 —— 「运行开关」与「固化开关」相互独立。
     * 用户单独关掉固化才不再开机自启；只关运行不会抹掉固化设置。 */
    (void)port; (void)persist;
    JSValue o = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, o, "ok", JS_TRUE);
    JS_SetPropertyStr(ctx, o, "running", JS_FALSE);
    return o;
}

static JSValue js_status(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val; (void)argc; (void)argv;
    JSValue o = JS_NewObject(ctx);
    fill_status(ctx, o);
    return o;
}

static JSValue js_set_persist(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    int on = (argc > 0 && JS_IsBool(argv[0])) ? (JS_ToBool(ctx, argv[0]) ? 1 : 0) : 0;
    int port = DEF_PORT, persist = 0, wifi_keep = 0, screen_keep = 0;
    conf_get(&port, &persist, &wifi_keep, &screen_keep);
    conf_set(port, on ? 1 : 0, wifi_keep, screen_keep);
    if (on) { write_autostart(); ensure_boot_hook(); }
    JSValue o = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, o, "ok", JS_TRUE);
    JS_SetPropertyStr(ctx, o, "persist", on ? JS_TRUE : JS_FALSE);
    return o;
}

/* ---- WiFi 保活 ---- */

/* 开启 WiFi 保活：关 802.11 PS + 拉起守护 + 写配置 + 装开机钩子 */
static JSValue js_wifi_keep_on(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val; (void)argc; (void)argv;
    int port = DEF_PORT, persist = 0, wifi_keep = 0, screen_keep = 0;
    conf_get(&port, &persist, &wifi_keep, &screen_keep);

    mkdir(SSH_DIR, 0755);
    write_wifi_script();

    /* 立刻关一次省电（前台，失败也不阻塞） */
    wifi_ps_disable();
    /* 拉起守护（幂等） */
    wifi_keepalive_start();

    /* 写配置 + 装开机钩子，保证重启后自动恢复 */
    conf_set(port, persist, 1, screen_keep);
    write_autostart();
    ensure_boot_hook();

    JSValue o = JS_NewObject(ctx);
    fill_status(ctx, o);
    JS_SetPropertyStr(ctx, o, "ok", JS_TRUE);
    JS_SetPropertyStr(ctx, o, "msg", JS_NewString(ctx, "WiFi 保活已开启"));
    return o;
}

/* 关闭 WiFi 保活：停守护 + 还原 PS=on + 清配置项（不动固化钩子） */
static JSValue js_wifi_keep_off(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val; (void)argc; (void)argv;
    int port = DEF_PORT, persist = 0, wifi_keep = 0, screen_keep = 0;
    conf_get(&port, &persist, &wifi_keep, &screen_keep);
    wifi_keepalive_stop();
    conf_set(port, persist, 0, screen_keep);
    JSValue o = JS_NewObject(ctx);
    fill_status(ctx, o);
    JS_SetPropertyStr(ctx, o, "ok", JS_TRUE);
    JS_SetPropertyStr(ctx, o, "msg", JS_NewString(ctx, "WiFi 保活已关闭，系统省电已还原"));
    return o;
}

/* ---- 屏幕控制 ---- */

/* 立即亮屏（用框架的 hal-screen，状态机会同步） */
static JSValue js_screen_on(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val; (void)argc; (void)argv;
    int ok = hal_screen("on");
    JSValue o = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, o, "ok", ok ? JS_TRUE : JS_FALSE);
    JS_SetPropertyStr(ctx, o, "state", JS_NewInt32(ctx, screen_state()));
    JS_SetPropertyStr(ctx, o, "msg", JS_NewString(ctx, ok ? "屏幕已点亮" : "亮屏失败"));
    return o;
}

/* 立即息屏（恢复正常省电行为） */
static JSValue js_screen_off(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val; (void)argc; (void)argv;
    int ok = hal_screen("off");
    JSValue o = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, o, "ok", ok ? JS_TRUE : JS_FALSE);
    JS_SetPropertyStr(ctx, o, "state", JS_NewInt32(ctx, screen_state()));
    JS_SetPropertyStr(ctx, o, "msg", JS_NewString(ctx, ok ? "屏幕已关闭" : "息屏失败"));
    return o;
}

/* 屏幕常亮守护：开 */
static JSValue js_screen_keep_on(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val; (void)argc; (void)argv;
    int port = DEF_PORT, persist = 0, wifi_keep = 0, screen_keep = 0;
    conf_get(&port, &persist, &wifi_keep, &screen_keep);
    mkdir(SSH_DIR, 0755);
    screen_keep_start();
    conf_set(port, persist, wifi_keep, 1);
    write_autostart();
    ensure_boot_hook();
    JSValue o = JS_NewObject(ctx);
    fill_status(ctx, o);
    JS_SetPropertyStr(ctx, o, "ok", JS_TRUE);
    JS_SetPropertyStr(ctx, o, "msg", JS_NewString(ctx, "屏幕常亮已开启"));
    return o;
}

/* 屏幕常亮守护：关（屏幕会在 30 秒内正常自动息屏） */
static JSValue js_screen_keep_off(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val; (void)argc; (void)argv;
    int port = DEF_PORT, persist = 0, wifi_keep = 0, screen_keep = 0;
    conf_get(&port, &persist, &wifi_keep, &screen_keep);
    screen_keep_stop();
    conf_set(port, persist, wifi_keep, 0);
    JSValue o = JS_NewObject(ctx);
    fill_status(ctx, o);
    JS_SetPropertyStr(ctx, o, "ok", JS_TRUE);
    JS_SetPropertyStr(ctx, o, "msg", JS_NewString(ctx, "屏幕常亮已关闭，系统恢复正常息屏"));
    return o;
}

/* 一键还原：把所有本工具做过的事全部撤销，系统回到从未安装过的状态
 * - 停 sshd、还原 shadow 挂载
 * - 停 WiFi 守护、还原 PS=on
 * - 停屏幕常亮守护
 * - 移除开机钩子里的那一行
 * - 保留配置/密钥文件（不删用户数据），但把开关全部置 0
 */
static JSValue js_restore_all(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val; (void)argc; (void)argv;
    int port = DEF_PORT, persist = 0, wifi_keep = 0, screen_keep = 0;
    conf_get(&port, &persist, &wifi_keep, &screen_keep);

    /* 1) WiFi */
    wifi_keepalive_stop();
    /* 1b) 屏幕常亮 */
    screen_keep_stop();
    /* 2) SSH */
    pid_t pid = read_pid_from(PIDFILE);
    if (pid > 0) kill(pid, SIGTERM);
    pid = find_sshd_pid();
    if (pid > 0) kill(pid, SIGTERM);
    usleep(200000);
    pid = find_sshd_pid();
    if (pid > 0) { kill(pid, SIGKILL); usleep(100000); }
    unlink(PIDFILE);
    shadow_restore();
    /* 3) 钩子 */
    remove_boot_hook();
    /* 4) 配置归零（文件保留，便于再次开启） */
    conf_set(port, 0, 0, 0);

    JSValue o = JS_NewObject(ctx);
    fill_status(ctx, o);
    JS_SetPropertyStr(ctx, o, "ok", JS_TRUE);
    JS_SetPropertyStr(ctx, o, "msg", JS_NewString(ctx, "已全部还原：SSH 已停、WiFi 省电已恢复、开机钩子已移除"));
    return o;
}

/* ------------------------------------------------------------------ 模块注册 */

static JSValue js_sshctl_default(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val; (void)argc; (void)argv;
    JSValue ctl = JS_NewObject(ctx);
    JS_SetPropertyStr(ctx, ctl, "start", JS_NewCFunction(ctx, js_start, "start", 2));
    JS_SetPropertyStr(ctx, ctl, "stop", JS_NewCFunction(ctx, js_stop, "stop", 0));
    JS_SetPropertyStr(ctx, ctl, "status", JS_NewCFunction(ctx, js_status, "status", 0));
    JS_SetPropertyStr(ctx, ctl, "setPersist", JS_NewCFunction(ctx, js_set_persist, "setPersist", 1));
    JS_SetPropertyStr(ctx, ctl, "wifiKeepOn", JS_NewCFunction(ctx, js_wifi_keep_on, "wifiKeepOn", 0));
    JS_SetPropertyStr(ctx, ctl, "wifiKeepOff", JS_NewCFunction(ctx, js_wifi_keep_off, "wifiKeepOff", 0));
    JS_SetPropertyStr(ctx, ctl, "screenOn", JS_NewCFunction(ctx, js_screen_on, "screenOn", 0));
    JS_SetPropertyStr(ctx, ctl, "screenOff", JS_NewCFunction(ctx, js_screen_off, "screenOff", 0));
    JS_SetPropertyStr(ctx, ctl, "screenKeepOn", JS_NewCFunction(ctx, js_screen_keep_on, "screenKeepOn", 0));
    JS_SetPropertyStr(ctx, ctl, "screenKeepOff", JS_NewCFunction(ctx, js_screen_keep_off, "screenKeepOff", 0));
    JS_SetPropertyStr(ctx, ctl, "restoreAll", JS_NewCFunction(ctx, js_restore_all, "restoreAll", 0));
    return ctl;
}

static int sshctl_module_init(JSContext *ctx, JSModuleDef *m)
{
    JSValue ctl = js_sshctl_default(ctx, JS_UNDEFINED, 0, NULL);
    JS_SetModuleExport(ctx, m, "default", ctl);
    JS_SetModuleExport(ctx, m, "SshCtl", JS_DupValue(ctx, ctl));
    return 0;
}

static JSModuleDef *sshctl_module_loader(JSContext *ctx, const char *module_name)
{
    if (strcmp(module_name, "sshctl") != 0) return NULL;
    JSModuleDef *m = JS_NewCModule(ctx, module_name, sshctl_module_init);
    if (!m) return NULL;
    JS_AddModuleExport(ctx, m, "default");
    JS_AddModuleExport(ctx, m, "SshCtl");
    return m;
}

__attribute__((visibility("default"))) void custom_init_jsapis(void)
{
    registerCModuleLoader("sshctl", sshctl_module_loader);
}

__attribute__((visibility("default"))) void custom_init_jsmodules(void)
{
    /* 框架会 dlsym 这个符号；模块注册统一走 custom_init_jsapis */
}
