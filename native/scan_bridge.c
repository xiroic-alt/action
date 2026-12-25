// 纯 C 原生扫描桥：在 OpenFalcon 进程内 fork 驱动 PenChat 原版 penchat-scanner，
// 接管摄像头租约(lease_ack)并在异常时兜底恢复系统 CaptureFrame/guardian_run。
// 只依赖 libc 与宿主导出的 QuickJS C API，不链接 libstdc++。
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <dirent.h>
#include <signal.h>
#include <poll.h>
#include <sys/types.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/prctl.h>
#include <pthread.h>

#include "quickjs.h"

// 编译期校验 JSValue 大小（OpenFalcon 64 位非 JS_PTR64 => JS_NAN_BOXING，8 字节）
_Static_assert(sizeof(JSValue) == 16, "QuickJS ABI mismatch: expected JS_PTR64 16-byte JSValue");

extern void registerCModuleLoader(const char *name, JSModuleDef *(*loader)(JSContext *, const char *));

#define PREVIEW_SIZE 262176
#define EVENT_MAX 128

typedef struct {
    char *items[EVENT_MAX];
    int head, tail, count;
} EventQueue;

static void eq_push(EventQueue *q, const char *s, size_t n) {
    if (q->count >= EVENT_MAX) {
        free(q->items[q->head]);
        q->items[q->head] = NULL;
        q->head = (q->head + 1) % EVENT_MAX;
        q->count--;
    }
    char *copy = (char *)malloc(n + 1);
    if (!copy) return;
    memcpy(copy, s, n);
    copy[n] = 0;
    q->items[q->tail] = copy;
    q->tail = (q->tail + 1) % EVENT_MAX;
    q->count++;
}
static char *eq_pop(EventQueue *q) {
    if (q->count == 0) return NULL;
    char *p = q->items[q->head];
    q->items[q->head] = NULL;
    q->head = (q->head + 1) % EVENT_MAX;
    q->count--;
    return p;
}

static int g_sock = -1;
static pid_t g_child = -1;
static int g_preview_fd = -1;
static unsigned char *g_preview = NULL;
static EventQueue g_events;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile int g_bg_running = 0;
static pthread_t g_bg_thread;
static uint64_t g_gen = 0;
static char g_session[64] = "";
static char g_last_lease[16384] = "";
static char g_out_dir[1024] = "";
static char g_status[512] = "idle";

static int find_file_path(const char *dir, char *out, size_t outsz) {
    // 优先查找笔上已安装的 PenChat 包，取资源最新的槽位（含我们的 melon 适配版）
    const char *bases[] = {
        "/userdisk/miniapp/data/mini_app/pkg/8001865309000004/a",
        "/userdisk/miniapp/data/mini_app/pkg/8001865309000004/b",
        "/userdisk/miniapp/data/mini_app/pkg/8001792332371649/a",
        "/userdisk/miniapp/data/mini_app/pkg/8001792332371649/b",
        NULL
    };
    int best_idx = -1;
    long best_mtime = 0;
    struct stat st;
    for (int i = 0; bases[i]; i++) {
        char p[1024];
        snprintf(p, sizeof(p), "%s/assets/bin/penchat-scanner", bases[i]);
        if (stat(p, &st) == 0 && (long)st.st_mtime >= best_mtime) {
            best_mtime = st.st_mtime;
            best_idx = i;
        }
    }
    if (best_idx < 0) return -1;
    snprintf(out, outsz, "%s", bases[best_idx]);
    (void)dir;
    return best_idx;
}

static int send_raw(const char *buf, size_t len) {
    if (g_sock < 0) return -1;
    for (int r = 0; r < 5; r++) {
        ssize_t n = send(g_sock, buf, len, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (n == (ssize_t)len) return 0;
        if (n < 0 && (errno == EINTR || errno == EAGAIN)) { usleep(2000); continue; }
        return -1;
    }
    return -1;
}

static int send_cmd(const char *type, int extra, const char *extra_json) {
    char buf[8192];
    uint64_t req = (uint64_t)(time(NULL) % 1000000000) * 1000 + (g_gen % 1000);
    int n;
    if (extra && extra_json) {
        n = snprintf(buf, sizeof(buf), "{\"v\":1,\"type\":\"%s\",\"generation\":%llu,\"session\":\"%s\",\"requestId\":%llu,%s}",
            type, (unsigned long long)g_gen, g_session, (unsigned long long)req, extra_json);
    } else {
        n = snprintf(buf, sizeof(buf), "{\"v\":1,\"type\":\"%s\",\"generation\":%llu,\"session\":\"%s\",\"requestId\":%llu}",
            type, (unsigned long long)g_gen, g_session, (unsigned long long)req);
    }
    if (n <= 0 || n >= (int)sizeof(buf)) return -1;
    return send_raw(buf, (size_t)n);
}

// 极简 JSON 字段提取（仅用于内部受控协议的 type/lease/guardians）
static const char *json_str(const char *s, const char *key, char *out, size_t outsz) {
    char pat[128];
    snprintf(pat, sizeof(pat), "\"%s\":\"", key);
    const char *p = strstr(s, pat);
    if (!p) return NULL;
    p += strlen(pat);
    size_t i = 0;
    while (*p && *p != '"' && i + 1 < outsz) {
        if (*p == '\\' && *(p + 1)) p++;
        out[i++] = *p++;
    }
    out[i] = 0;
    return out;
}
static long json_num(const char *s, const char *key, long defv) {
    char pat[128];
    snprintf(pat, sizeof(pat), "\"%s\":", key);
    const char *p = strstr(s, pat);
    if (!p) return defv;
    p += strlen(pat);
    while (*p == ' ') p++;
    long v=0; int neg=0; if(*p=='-'){neg=1;p++;} while(*p>='0'&&*p<='9'){v=v*10+(*p-'0');p++;} return neg?-v:v;
}

// 提取 lease 中 guardian pid 数组并向处于 T 状态的 guardian 发 SIGCONT、关灯
static void recover_guardians_from_lease(const char *lease_json) {
    if (!lease_json || !*lease_json) return;
    const char *g = strstr(lease_json, "\"guardians\":[");
    if (!g) return;
    const char *end = strchr(g, ']');
    if (!end) return;
    const char *p = g;
    while ((p = strstr(p, "\"pid\":")) != NULL && p < end) {
        p += 6;
        int pid = 0; while (*p >= '0' && *p <= '9') { pid = pid * 10 + (*p - '0'); p++; }
        if (pid > 1) {
            char stp[128], stb[256];
            snprintf(stp, sizeof(stp), "/proc/%d/stat", pid);
            FILE *f = fopen(stp, "r");
            if (f) {
                size_t n = fread(stb, 1, sizeof(stb) - 1, f);
                fclose(f);
                stb[n] = 0;
                char *rp = strrchr(stb, ')');
                if (rp && rp[2] == 'T') {
                    // 写灯 GPIO 0（保险起见，如果存在 gpio43 则写 0）
                    int gf = open("/sys/class/gpio/gpio43/value", O_WRONLY);
                    if (gf >= 0) { write(gf, "0", 1); close(gf); }
                    int led = open("/sys/class/leds/led0/brightness", O_WRONLY);
                    if (led >= 0) { write(led, "0", 1); close(led); }
                    kill(pid, SIGCONT);
                }
            }
        }
    }
}

static void cleanup_worker(int kill_hard) {
    if (g_sock >= 0) { close(g_sock); g_sock = -1; }
    if (g_child > 0) {
        if (!kill_hard) {
            int st = 0;
            pid_t r = waitpid(g_child, &st, WNOHANG);
            if (r == 0) {
                kill(g_child, SIGTERM);
                for (int i = 0; i < 20; i++) {
                    usleep(50000);
                    r = waitpid(g_child, &st, WNOHANG);
                    if (r != 0) break;
                }
                if (r == 0) { kill(g_child, SIGKILL); }
            }
        } else {
            kill(g_child, SIGKILL);
        }
        // 兜底恢复系统 guardian（若仍被 SIGSTOP 冻结）
        recover_guardians_from_lease(g_last_lease);
        int t = open("/tmp/penchat-guardian-recover.sh", O_RDONLY);
        if (t >= 0) close(t);
        g_child = -1;
    }
    if (g_preview) { munmap(g_preview, PREVIEW_SIZE); g_preview = NULL; }
    if (g_preview_fd >= 0) { close(g_preview_fd); g_preview_fd = -1; }
    strcpy(g_status, "stopped");
}

static void process_one_packet(const char *buf, size_t n) {
    // 深拷贝到 malloc，入队列前先处理协议内建 ACK
    eq_push(&g_events, buf, n);
    char type[64] = "";
    if (!json_str(buf, "type", type, sizeof(type))) return;
    if (strcmp(type, "lease") == 0) {
        if (n < sizeof(g_last_lease)) { memcpy(g_last_lease, buf, n); g_last_lease[n] = 0; }
        // 构造去掉 "lease":{...} 后的 JSON 回执（保留原字段其余部分）
        const char *lp = strstr(buf, "\"lease\":");
        char out[16384];
        if (lp) {
            const char *lb = strchr(lp, '{');
            if (lb) {
                int depth = 0; const char *le = lb;
                while (*le) { if (*le == '{') depth++; else if (*le == '}') { depth--; if (depth == 0) { le++; break; } } le++; }
                // 去掉前面的逗号（如果有）
                const char *cut_start = lp;
                while (cut_start > buf && (*(cut_start - 1) == ',' || *(cut_start - 1) == ' ')) cut_start--;
                // 复制前半段（带 generation/session/requestId）
                size_t pre = (size_t)(cut_start - buf);
                int m = snprintf(out, sizeof(out), "{\"v\":1,\"type\":\"lease_ack\",\"generation\":%llu,\"session\":\"%s\"}",
                    (unsigned long long)json_num(buf, "generation", g_gen), g_session);
                (void)pre; (void)out; (void)m;
                // 直接用精确字段生成（避免复杂括号解析边界问题），包含 lease_stage
                char stage[64] = "";
                json_str(buf, "lease_stage", stage, sizeof(stage));
                int len = snprintf(out, sizeof(out), "{\"v\":1,\"type\":\"lease_ack\",\"generation\":%llu,\"session\":\"%s\",\"requestId\":%llu,\"lease_stage\":\"%s\"}",
                    (unsigned long long)json_num(buf, "generation", g_gen), g_session,
                    (unsigned long long)json_num(buf, "requestId", 0), stage);
                if (len > 0) send_raw(out, (size_t)len);
                return;
            }
        }
    } else if (strcmp(type, "media_yield") == 0) {
        // 回 media_ack
        char out[1024];
        int len = snprintf(out, sizeof(out), "{\"v\":1,\"type\":\"media_ack\",\"generation\":%llu,\"session\":\"%s\"}",
            (unsigned long long)json_num(buf, "generation", g_gen), g_session);
        if (len > 0) send_raw(out, (size_t)len);
    } else if (strcmp(type, "ready") == 0) {
        strcpy(g_status, "ready");
    } else if (strcmp(type, "fatal") == 0 || strcmp(type, "error") == 0) {
        char err[256] = ""; json_str(buf, "error", err, sizeof(err));
        if (!err[0]) json_str(buf, "reason", err, sizeof(err));
        snprintf(g_status, sizeof(g_status), "error:%s", err);
    }
}

static void pump_socket_locked(void);
static void pump_socket(void) {
    pthread_mutex_lock(&g_lock);
    pump_socket_locked();
    pthread_mutex_unlock(&g_lock);
}
static void pump_socket_locked(void) {
    if (g_sock < 0) return;
    for (int i = 0; i < 24; i++) {
        struct pollfd pfd = { g_sock, POLLIN, 0 };
        if (poll(&pfd, 1, 0) <= 0) break;
        if (pfd.revents & (POLLHUP | POLLERR | POLLNVAL)) {
            recover_guardians_from_lease(g_last_lease);
            strcpy(g_status, "exited");
            close(g_sock); g_sock = -1;
            break;
        }
        char buf[32768];
        ssize_t n = recv(g_sock, buf, sizeof(buf), MSG_DONTWAIT);
        if (n <= 0) break;
        process_one_packet(buf, (size_t)n);
    }
}

static void *bg_loop(void *arg) {
    (void)arg;
    while (g_bg_running) {
        pthread_mutex_lock(&g_lock);
        if (g_sock >= 0) pump_socket_locked();
        // 检查子进程是否已退出（防 SIGCHLD=SIG_IGN 导致 ECHILD）
        if (g_child > 0) {
            int st = 0;
            pid_t r = waitpid(g_child, &st, WNOHANG);
            if (r > 0 || (r < 0 && errno == ECHILD && g_sock < 0)) {
                if (g_sock >= 0) { close(g_sock); g_sock = -1; }
                recover_guardians_from_lease(g_last_lease);
                strcpy(g_status, "exited");
                g_child = -1;
            }
        }
        pthread_mutex_unlock(&g_lock);
        usleep(40000);
    }
    return NULL;
}

static void ensure_bg_thread(void) {
    if (g_bg_running) return;
    g_bg_running = 1;
    if (pthread_create(&g_bg_thread, NULL, bg_loop, NULL) != 0) g_bg_running = 0;
    else pthread_detach(g_bg_thread);
}

static JSValue js_start(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    char custom_dir[1024] = "";
    char base_dir[1024] = "";
    if (argc > 0) {
        const char *od = JS_ToCString(ctx, argv[0]);
        if (od) { snprintf(custom_dir, sizeof(custom_dir), "%s", od); JS_FreeCString(ctx, od); }
    }
    if (argc > 1) {
        const char *wd = JS_ToCString(ctx, argv[1]);
        if (wd) { snprintf(base_dir, sizeof(base_dir), "%s", wd); JS_FreeCString(ctx, wd); }
    }
    if (base_dir[0] == 0 && find_file_path(NULL, base_dir, sizeof(base_dir)) < 0)
        return JS_ThrowInternalError(ctx, "未找到本笔上的 penchat-scanner（请先安装原版 PenChat）");
    // 每次显式 start 都重建干净会话，避免旧进程卡在 disarmed / 无轮询状态
    if (g_sock >= 0 || g_child > 0) {
        send_cmd("disarm", 0, NULL);
        for (int i = 0; i < 15; i++) { pump_socket(); usleep(20000); }
        cleanup_worker(0);
    }

    char bin[1200], res[1200], lib[1200];
    snprintf(bin, sizeof(bin), "%s/assets/bin/penchat-scanner", base_dir);
    snprintf(res, sizeof(res), "%s/assets/scanner", base_dir);
    snprintf(lib, sizeof(lib), "%s/assets/scanner/lib", base_dir);
    chmod(bin, 0755);
    (void)res;

    const char *od = custom_dir[0] ? custom_dir : "/tmp/penchat-of-scan";
    mkdir(od, 0700);
    snprintf(g_out_dir, sizeof(g_out_dir), "%s", od);

    int sv[2] = {-1, -1};
    if (socketpair(AF_UNIX, SOCK_SEQPACKET, 0, sv) != 0)
        return JS_ThrowInternalError(ctx, "socketpair failed: %s", strerror(errno));
    int mpfd = memfd_create("penchat_preview", MFD_CLOEXEC);
    if (mpfd < 0 || ftruncate(mpfd, PREVIEW_SIZE) != 0) {
        close(sv[0]); close(sv[1]); if (mpfd >= 0) close(mpfd);
        return JS_ThrowInternalError(ctx, "memfd failed");
    }
    unsigned char *pv = (unsigned char *)mmap(NULL, PREVIEW_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, mpfd, 0);
    if (pv == MAP_FAILED) { close(sv[0]); close(sv[1]); close(mpfd); return JS_ThrowInternalError(ctx, "mmap failed"); }

    char fd3[16] = "3", fd4[16] = "4";
    char *args[11];
    args[0] = bin; args[1] = "--bridge-fd"; args[2] = fd3;
    args[3] = "--preview-fd"; args[4] = fd4; args[5] = "--resources"; args[6] = res;
    args[7] = "--data-dir"; args[8] = g_out_dir; args[9] = NULL; args[10] = NULL;

    g_bg_running = 0;
    usleep(60000);
    signal(SIGCHLD, SIG_DFL);
    pid_t pid = fork();
    if (pid < 0) {
        munmap(pv, PREVIEW_SIZE); close(sv[0]); close(sv[1]); close(mpfd);
        return JS_ThrowInternalError(ctx, "fork failed: %s", strerror(errno));
    }
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGKILL);
        unsetenv("LD_PRELOAD"); unsetenv("LD_AUDIT");
        setenv("LD_LIBRARY_PATH", lib, 1);
        setenv("OPENCV_OPENCL_RUNTIME", "disabled", 1);
        setenv("OPENBLAS_NUM_THREADS", "1", 1);
        setenv("OMP_NUM_THREADS", "1", 1);
        dup2(sv[1], 3);
        dup2(mpfd, 4);
        int dn = open("/dev/null", O_WRONLY);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 4) close(dn); }
        for (int fd = 5; fd < 256; fd++) close(fd);
        execve(bin, args, environ);
        _exit(127);
    }

    close(sv[1]);
    g_sock = sv[0]; g_child = pid; g_preview_fd = mpfd; g_preview = pv;
    g_gen++;
    snprintf(g_session, sizeof(g_session), "ofpc%llu", (unsigned long long)time(NULL));
    g_last_lease[0] = 0;
    for (int i = 0; i < g_events.count; i++) free(g_events.items[i]);
    memset(&g_events, 0, sizeof(g_events));
    snprintf(g_status, sizeof(g_status), "starting");

    ensure_bg_thread();
    send_cmd("arm", 1, "\"pen_input_enabled\":true,\"paused\":false,\"observe_only\":false");
    return JS_NewBool(ctx, 1);
}

static JSValue js_poll(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)argc; (void)argv;
    pthread_mutex_lock(&g_lock);
    char statusCopy[512];
    strncpy(statusCopy, g_status, sizeof(statusCopy) - 1);
    statusCopy[sizeof(statusCopy) - 1] = 0;
    char *ev_list[128]; int cnt = 0;
    while (g_events.count > 0 && cnt < 128) {
        char *s = eq_pop(&g_events);
        if (s && s[0] == '{') ev_list[cnt++] = s;
        else if (s) free(s);
    }
    uint64_t genCopy = g_gen;
    pthread_mutex_unlock(&g_lock);

    size_t cap = 65536 + 4096;
    char *out = (char *)calloc(1, cap);
    if (!out) { for (int i = 0; i < cnt; i++) free(ev_list[i]); return JS_NULL; }
    size_t pos = 0;
    pos += (size_t)snprintf(out + pos, cap - pos, "{\"status\":\"");
    for (const char *p = statusCopy; *p && pos < 2000; p++) {
        if (*p == '"' || *p == '\\') { out[pos++] = '\\'; }
        out[pos++] = *p;
    }
    pos += (size_t)snprintf(out + pos, cap - pos, "\",\"events\":[");
    int emitted = 0;
    for (int i = 0; i < cnt; i++) {
        size_t len = strlen(ev_list[i]);
        if (len > 2 && len < 32000 && ev_list[i][0] == '{' && ev_list[i][len-1] == '}' && pos + len + 32 < cap) {
            if (emitted > 0) out[pos++] = ',';
            memcpy(out + pos, ev_list[i], len);
            pos += len;
            emitted++;
        }
        free(ev_list[i]);
    }
    pos += (size_t)snprintf(out + pos, cap - pos, "],\"generation\":%llu}", (unsigned long long)genCopy);
    JSValue r = JS_NewString(ctx, out);
    free(out);
    return r;
}

static JSValue js_command(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val;
    const char *cmd = argc > 0 ? JS_ToCString(ctx, argv[0]) : NULL;
    const char *extra = argc > 1 ? JS_ToCString(ctx, argv[1]) : NULL;
    int rc = -1;
    if (cmd) rc = send_cmd(cmd, 0, extra && *extra ? extra : NULL);
    if (cmd) JS_FreeCString(ctx, cmd);
    if (extra) JS_FreeCString(ctx, extra);
    pump_socket();
    return JS_NewInt32(ctx, rc);
}

static JSValue js_stop(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)argc; (void)argv;
    g_bg_running = 0;
    usleep(60000);
    if (g_sock >= 0) {
        send_cmd("disarm", 0, NULL);
        for (int i = 0; i < 20; i++) { pump_socket(); usleep(15000); }
    }
    cleanup_worker(0);
    return JS_NewBool(ctx, 1);
}

static JSValue js_preview(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv) {
    (void)this_val; (void)argc; (void)argv;
    // 返回灰度像素的 base64 以及宽高（seqlock 读）
    if (!g_preview) return JS_NULL;
    uint32_t s1, s2, w, h;
    memcpy(&s1, g_preview, 4);
    if (s1 == 0 || (s1 & 1)) return JS_NULL;
    memcpy(&w, g_preview + 8, 4);
    memcpy(&h, g_preview + 12, 4);
    if (w == 0 || h == 0 || w > 1024 || h > 256) return JS_NULL;
    size_t n = (size_t)w * h;
    char b64buf[360000];
    const char *chars = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/=";
    size_t op = 0;
    const unsigned char *px = g_preview + 32;
    for (size_t i = 0; i < n; i += 3) {
        unsigned a = px[i];
        unsigned b = (i + 1 < n) ? px[i + 1] : 0;
        unsigned c = (i + 2 < n) ? px[i + 2] : 0;
        b64buf[op++] = chars[(a >> 2) & 63];
        b64buf[op++] = chars[((a & 3) << 4) | (b >> 4)];
        b64buf[op++] = (i + 1 < n) ? chars[((b & 15) << 2) | (c >> 6)] : '=';
        b64buf[op++] = (i + 2 < n) ? chars[c & 63] : '=';
    }
    b64buf[op] = 0;
    memcpy(&s2, g_preview, 4);
    if (s1 != s2 || (s2 & 1)) return JS_NULL;
    char head[64];
    int hl = snprintf(head, sizeof(head), "data:image/raw;base64,");
    (void)hl;
    // 直接返回带 w/h 的 JSON，由 JS 写入 data 或 canvas
    size_t jsonsz = op + 128;
    char *jb = (char *)malloc(jsonsz);
    if (!jb) return JS_NULL;
    snprintf(jb, jsonsz, "{\"w\":%u,\"h\":%u,\"b64\":\"%s\"}", w, h, b64buf);
    JSValue res = JS_NewString(ctx, jb);
    free(jb);
    return res;
}

static int mod_init(JSContext *ctx, JSModuleDef *m) {
    JSValue obj = JS_NewObject(ctx);
    JSValue f1 = JS_NewCFunction(ctx, js_start, "start", 2);
    JSValue f2 = JS_NewCFunction(ctx, js_poll, "poll", 0);
    JSValue f3 = JS_NewCFunction(ctx, js_command, "command", 2);
    JSValue f4 = JS_NewCFunction(ctx, js_stop, "stop", 0);
    JSValue f5 = JS_NewCFunction(ctx, js_preview, "preview", 0);
    JS_SetPropertyStr(ctx, obj, "start", JS_DupValue(ctx, f1));
    JS_SetPropertyStr(ctx, obj, "poll", JS_DupValue(ctx, f2));
    JS_SetPropertyStr(ctx, obj, "command", JS_DupValue(ctx, f3));
    JS_SetPropertyStr(ctx, obj, "stop", JS_DupValue(ctx, f4));
    JS_SetPropertyStr(ctx, obj, "preview", JS_DupValue(ctx, f5));
    JS_SetModuleExport(ctx, m, "start", f1);
    JS_SetModuleExport(ctx, m, "poll", f2);
    JS_SetModuleExport(ctx, m, "command", f3);
    JS_SetModuleExport(ctx, m, "stop", f4);
    JS_SetModuleExport(ctx, m, "preview", f5);
    JS_SetModuleExport(ctx, m, "default", obj);
    return 0;
}
static JSModuleDef *scan_loader(JSContext *ctx, const char *module_name) {
    JSModuleDef *m = JS_NewCModule(ctx, module_name, mod_init);
    if (!m) return NULL;
    JS_AddModuleExport(ctx, m, "start");
    JS_AddModuleExport(ctx, m, "poll");
    JS_AddModuleExport(ctx, m, "command");
    JS_AddModuleExport(ctx, m, "stop");
    JS_AddModuleExport(ctx, m, "preview");
    JS_AddModuleExport(ctx, m, "default");
    return m;
}

__attribute__((visibility("default")))
void custom_init_jsapis(void) {
    memset(&g_events, 0, sizeof(g_events));
    registerCModuleLoader("penchatscan", scan_loader);
}

__attribute__((visibility("default")))
void custom_init_jsmodules(void) { custom_init_jsapis(); }
