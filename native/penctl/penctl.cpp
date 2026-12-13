/*
 * penctl — PenAgent 词典笔端原生模块（libjsapi_penctl.so，JS 侧 import { Penctl } from 'penctl'）
 *
 * 只做三件事，全部在 POSIX 上从零实现，不链接第三方库：
 *   1) shell 执行：fork + /bin/sh -c，独立进程组，超时整组 SIGKILL，输出有上限；
 *   2) HTTPS 客户端：TLS 走设备自带的 libssl.so.1.1，用 dlopen 载入（构建期不需要 openssl 头文件）；
 *      请求签名 HMAC-SHA256 由本模块内实现，密钥不出 native 层；
 *   3) 后台 worker 线程：长轮询 → 执行 → 回报。JS 线程永远不做网络和等待，
 *      只调 status() 取快照，避免长轮询把界面冻住几十秒。
 *
 * 授权模型（与服务器一致）：worker 每次心跳上报 autoUntil；服务器只在窗口内接受命令。
 * 窗口由用户在笔上亲手设置，这个模块不会自己延长它。
 */

#include <jsmodules/JSCModuleExtension.h>
#include <jquick_config.h>
#include <jqutil_v2/jqutil.h>
#include <jqutil_v2/JQPublishObject.h>

#include <arpa/inet.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <exception>
#include <map>
#include <mutex>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

using namespace JQUTIL_NS;

/* ============================ 基础设施 ============================ */

static std::string jsonEsc(const std::string &v)
{
    std::string out;
    out.reserve(v.size() + 16);
    for (size_t i = 0; i < v.size(); i++) {
        unsigned char c = (unsigned char)v[i];
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buf[8];
                snprintf(buf, sizeof(buf), "\\u%04x", c);
                out += buf;
            } else {
                out += (char)c;
            }
        }
    }
    return out;
}

/* 极简 JSON 取值：只在"服务器回包"这种已知格式上用，取不到返回空串。 */
static std::string jsonStr(const std::string &json, const std::string &key)
{
    std::string needle = "\"" + key + "\":";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return std::string();
    size_t i = pos + needle.size();
    while (i < json.size() && (json[i] == ' ' || json[i] == '\n')) i++;
    if (i >= json.size() || json[i] != '"') return std::string();
    i++;
    std::string out;
    while (i < json.size() && json[i] != '"') {
        if (json[i] == '\\' && i + 1 < json.size()) {
            char n = json[i + 1];
            if (n == 'n') out += '\n';
            else if (n == 't') out += '\t';
            else if (n == 'r') out += '\r';
            else out += n;
            i += 2;
            continue;
        }
        out += json[i++];
    }
    return out;
}

static long long jsonNum(const std::string &json, const std::string &key)
{
    std::string needle = "\"" + key + "\":";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return 0;
    size_t i = pos + needle.size();
    while (i < json.size() && (json[i] == ' ' || json[i] == '\n')) i++;
    long long v = 0;
    bool neg = false;
    if (i < json.size() && json[i] == '-') { neg = true; i++; }
    bool any = false;
    while (i < json.size() && json[i] >= '0' && json[i] <= '9') {
        v = v * 10 + (json[i] - '0');
        any = true;
        i++;
    }
    if (!any) return 0;
    return neg ? -v : v;
}

static std::string hexOf(const unsigned char *data, size_t len)
{
    static const char *tbl = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; i++) {
        out += tbl[(data[i] >> 4) & 0xf];
        out += tbl[data[i] & 0xf];
    }
    return out;
}

static std::string randomHex(size_t bytes)
{
    std::vector<unsigned char> buf(bytes);
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd >= 0) {
        size_t got = 0;
        while (got < buf.size()) {
            ssize_t n = read(fd, buf.data() + got, buf.size() - got);
            if (n <= 0) break;
            got += (size_t)n;
        }
        close(fd);
    }
    /* /dev/urandom 不可用时退化为时间+pid，仍然能保证每次不同 */
    if (buf.empty()) {
        unsigned long long seed = (unsigned long long)time(nullptr) ^ ((unsigned long long)getpid() << 32);
        for (size_t i = 0; i < bytes; i++) buf[i] = (unsigned char)(seed >> ((i % 8) * 8));
    }
    return hexOf(buf.data(), buf.size());
}

static std::string readTextFile(const std::string &path)
{
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return std::string();
    std::string out;
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    fclose(f);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == '\0')) out.pop_back();
    return out;
}

/** 原子写：先写临时文件再 rename，避免掉电留下半份配置。 */
static bool writeFileAtomic(const std::string &path, const std::string &data)
{
    std::string tmp = path + ".tmp";
    FILE *f = fopen(tmp.c_str(), "wb");
    if (!f) return false;
    size_t n = fwrite(data.data(), 1, data.size(), f);
    fflush(f);
    fclose(f);
    if (n != data.size()) {
        unlink(tmp.c_str());
        return false;
    }
    if (rename(tmp.c_str(), path.c_str()) != 0) {
        unlink(tmp.c_str());
        return false;
    }
    return true;
}

static bool mkdirsOf(const std::string &path)
{
    if (path.empty()) return false;
    size_t pos = 0;
    while ((pos = path.find('/', pos + 1)) != std::string::npos) {
        std::string dir = path.substr(0, pos);
        if (!dir.empty()) mkdir(dir.c_str(), 0755);
    }
    return true;
}

static long long nowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

/* ============================ SHA-256 / HMAC ============================ */

struct Sha256 {
    uint32_t h[8];
    uint64_t len;
    unsigned char buf[64];
    size_t used;

    Sha256()
    {
        h[0] = 0x6a09e667; h[1] = 0xbb67ae85; h[2] = 0x3c6ef372; h[3] = 0xa54ff53a;
        h[4] = 0x510e527f; h[5] = 0x9b05688c; h[6] = 0x1f83d9ab; h[7] = 0x5be0cd19;
        len = 0;
        used = 0;
    }

    static uint32_t rotr(uint32_t x, uint32_t n) { return (x >> n) | (x << (32 - n)); }

    void block(const unsigned char *p)
    {
        static const uint32_t K[64] = {
            0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
            0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
            0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
            0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
            0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
            0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
            0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
            0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
        uint32_t w[64];
        for (int i = 0; i < 16; i++) {
            w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) |
                   ((uint32_t)p[i * 4 + 2] << 8) | (uint32_t)p[i * 4 + 3];
        }
        for (int i = 16; i < 64; i++) {
            uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; i++) {
            uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            uint32_t ch = (e & f) ^ ((~e) & g);
            uint32_t t1 = hh + S1 + ch + K[i] + w[i];
            uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t t2 = S0 + maj;
            hh = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    void update(const unsigned char *p, size_t n)
    {
        len += n;
        while (n > 0) {
            size_t take = 64 - used;
            if (take > n) take = n;
            memcpy(buf + used, p, take);
            used += take;
            p += take;
            n -= take;
            if (used == 64) {
                block(buf);
                used = 0;
            }
        }
    }

    void finish(unsigned char out[32])
    {
        uint64_t bits = len * 8;
        unsigned char pad = 0x80;
        update(&pad, 1);
        unsigned char zero = 0;
        while (used != 56) update(&zero, 1);
        unsigned char lenbuf[8];
        for (int i = 0; i < 8; i++) lenbuf[i] = (unsigned char)(bits >> (56 - i * 8));
        update(lenbuf, 8);
        for (int i = 0; i < 8; i++) {
            out[i * 4] = (unsigned char)(h[i] >> 24);
            out[i * 4 + 1] = (unsigned char)(h[i] >> 16);
            out[i * 4 + 2] = (unsigned char)(h[i] >> 8);
            out[i * 4 + 3] = (unsigned char)h[i];
        }
    }
};

static std::string sha256Hex(const std::string &data)
{
    Sha256 s;
    s.update((const unsigned char *)data.data(), data.size());
    unsigned char out[32];
    s.finish(out);
    return hexOf(out, 32);
}

static std::string hmacSha256Hex(const std::string &key, const std::string &msg)
{
    unsigned char k[64];
    memset(k, 0, sizeof(k));
    if (key.size() > 64) {
        Sha256 s;
        s.update((const unsigned char *)key.data(), key.size());
        unsigned char d[32];
        s.finish(d);
        memcpy(k, d, 32);
    } else {
        memcpy(k, key.data(), key.size());
    }
    unsigned char ipad[64], opad[64];
    for (int i = 0; i < 64; i++) {
        ipad[i] = (unsigned char)(k[i] ^ 0x36);
        opad[i] = (unsigned char)(k[i] ^ 0x5c);
    }
    Sha256 inner;
    inner.update(ipad, 64);
    inner.update((const unsigned char *)msg.data(), msg.size());
    unsigned char id[32];
    inner.finish(id);
    Sha256 outer;
    outer.update(opad, 64);
    outer.update(id, 32);
    unsigned char od[32];
    outer.finish(od);
    return hexOf(od, 32);
}

/* ============================ shell 执行 ============================ */

struct ExecResult {
    int code;
    std::string stdoutText;
    std::string stderrText;
    long long elapsedMs;
    bool timedOut;
};

static void setNonBlock(int fd)
{
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0) fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

/**
 * 跑一条 shell 命令。要点：
 *  - 子进程单独进程组，超时直接 kill(-pgid)，避免只杀 sh 留下孙进程；
 *  - 输出上限 128KB（服务端还会再截断到 64KB），防止 `yes` 之类把内存吃满；
 *  - 只用 poll + 非阻塞读，本函数不持有任何全局锁。
 */
static ExecResult runShell(const std::string &cmd, int timeoutMs)
{
    ExecResult r;
    r.code = -1;
    r.elapsedMs = 0;
    r.timedOut = false;
    long long start = nowMs();

    int outPipe[2] = {-1, -1};
    int errPipe[2] = {-1, -1};
    if (pipe(outPipe) != 0) throw std::runtime_error("pipe 失败");
    if (pipe(errPipe) != 0) {
        close(outPipe[0]); close(outPipe[1]);
        throw std::runtime_error("pipe 失败");
    }

    pid_t pid = fork();
    if (pid < 0) {
        close(outPipe[0]); close(outPipe[1]); close(errPipe[0]); close(errPipe[1]);
        throw std::runtime_error("fork 失败");
    }
    if (pid == 0) {
        /* 子进程：新进程组 + 重定向 */
        setpgid(0, 0);
        dup2(outPipe[1], STDOUT_FILENO);
        dup2(errPipe[1], STDERR_FILENO);
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) dup2(devnull, STDIN_FILENO);
        close(outPipe[0]); close(outPipe[1]);
        close(errPipe[0]); close(errPipe[1]);
        execl("/bin/sh", "sh", "-c", cmd.c_str(), (char *)nullptr);
        _exit(127);
    }

    setpgid(pid, pid);
    close(outPipe[1]);
    close(errPipe[1]);
    setNonBlock(outPipe[0]);
    setNonBlock(errPipe[0]);

    const size_t kCap = 128 * 1024;
    bool outOpen = true, errOpen = true;
    bool killed = false;
    std::string out, err;
    char buf[4096];

    while (outOpen || errOpen) {
        struct pollfd fds[2];
        int nfds = 0;
        int iOut = -1, iErr = -1;
        if (outOpen) { fds[nfds].fd = outPipe[0]; fds[nfds].events = POLLIN; iOut = nfds++; }
        if (errOpen) { fds[nfds].fd = errPipe[0]; fds[nfds].events = POLLIN; iErr = nfds++; }

        long long elapsed = nowMs() - start;
        long long left = (long long)timeoutMs - elapsed;
        if (left <= 0) {
            if (!killed) {
                kill(-pid, SIGKILL);
                killed = true;
                r.timedOut = true;
            }
            break;
        }
        int waitMs = (int)(left > 500 ? 500 : left);
        int pr = poll(fds, nfds, waitMs);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) continue;

        if (iOut >= 0 && (fds[iOut].revents & (POLLIN | POLLHUP))) {
            ssize_t n = read(outPipe[0], buf, sizeof(buf));
            if (n > 0) {
                if (out.size() < kCap) out.append(buf, (size_t)n);
            } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
                outOpen = false;
            }
        }
        if (iErr >= 0 && (fds[iErr].revents & (POLLIN | POLLHUP))) {
            ssize_t n = read(errPipe[0], buf, sizeof(buf));
            if (n > 0) {
                if (err.size() < kCap) err.append(buf, (size_t)n);
            } else if (n == 0 || (n < 0 && errno != EAGAIN && errno != EINTR)) {
                errOpen = false;
            }
        }
        if (r.timedOut) break;
    }

    close(outPipe[0]);
    close(errPipe[0]);
    if (!killed) {
        /* 正常结束后也可能有孙进程占着管道：再给一小段时间，然后强杀整组 */
        long long left = (long long)timeoutMs - (nowMs() - start);
        int status = 0;
        bool reaped = false;
        for (int i = 0; i < 20; i++) {
            pid_t w = waitpid(pid, &status, WNOHANG);
            if (w == pid) {
                reaped = true;
                break;
            }
            if (left <= 0) break;
            usleep(50000);
            left -= 50;
        }
        if (!reaped) {
            kill(-pid, SIGKILL);
            waitpid(pid, &status, 0);
        }
        if (WIFEXITED(status)) r.code = WEXITSTATUS(status);
        else if (WIFSIGNALED(status)) r.code = 128 + WTERMSIG(status);
        else r.code = -1;
    } else {
        int status = 0;
        waitpid(pid, &status, 0);
        r.code = 124; /* 与 coreutils timeout 的约定一致 */
    }

    r.stdoutText = out;
    r.stderrText = err;
    r.elapsedMs = nowMs() - start;
    return r;
}

/* ============================ HTTPS（dlopen libssl） ============================ */

struct SslApi {
    void *handle = nullptr;
    void *(*TLS_client_method)() = nullptr;
    void *(*SSL_CTX_new)(void *) = nullptr;
    void (*SSL_CTX_free)(void *) = nullptr;
    int (*SSL_CTX_set_verify)(void *, int, void *) = nullptr;
    int (*SSL_CTX_set_default_verify_paths)(void *) = nullptr;
    void *(*SSL_new)(void *) = nullptr;
    void (*SSL_free)(void *) = nullptr;
    int (*SSL_set_fd)(void *, int) = nullptr;
    int (*SSL_connect)(void *) = nullptr;
    int (*SSL_read)(void *, void *, int) = nullptr;
    int (*SSL_write)(void *, const void *, int) = nullptr;
    int (*SSL_get_error)(void *, int) = nullptr;
    long (*SSL_ctrl)(void *, int, long, void *) = nullptr;
    int (*SSL_shutdown)(void *) = nullptr;
    bool ok = false;
    std::string err;
};

static SslApi &sslApi()
{
    static SslApi api;
    static std::once_flag once;
    std::call_once(once, []() {
        const char *cands[] = {"libssl.so.1.1", "libssl.so.3", "libssl.so"};
        for (const char *name : cands) {
            void *h = dlopen(name, RTLD_NOW | RTLD_GLOBAL);
            if (!h) continue;
            SslApi &a = api;
            a.TLS_client_method = (void *(*)())dlsym(h, "TLS_client_method");
            a.SSL_CTX_new = (void *(*)(void *))dlsym(h, "SSL_CTX_new");
            a.SSL_CTX_free = (void (*)(void *))dlsym(h, "SSL_CTX_free");
            a.SSL_CTX_set_verify = (int (*)(void *, int, void *))dlsym(h, "SSL_CTX_set_verify");
            a.SSL_CTX_set_default_verify_paths = (int (*)(void *))dlsym(h, "SSL_CTX_set_default_verify_paths");
            a.SSL_new = (void *(*)(void *))dlsym(h, "SSL_new");
            a.SSL_free = (void (*)(void *))dlsym(h, "SSL_free");
            a.SSL_set_fd = (int (*)(void *, int))dlsym(h, "SSL_set_fd");
            a.SSL_connect = (int (*)(void *))dlsym(h, "SSL_connect");
            a.SSL_read = (int (*)(void *, void *, int))dlsym(h, "SSL_read");
            a.SSL_write = (int (*)(void *, const void *, int))dlsym(h, "SSL_write");
            a.SSL_get_error = (int (*)(void *, int))dlsym(h, "SSL_get_error");
            a.SSL_ctrl = (long (*)(void *, int, long, void *))dlsym(h, "SSL_ctrl");
            a.SSL_shutdown = (int (*)(void *))dlsym(h, "SSL_shutdown");
            if (a.TLS_client_method && a.SSL_CTX_new && a.SSL_new && a.SSL_connect && a.SSL_read && a.SSL_write) {
                a.handle = h;
                a.ok = true;
                return;
            }
            dlclose(h);
        }
        api.err = "设备上没有可用的 libssl（HTTPS 不可用）";
    });
    return api;
}

struct Url {
    std::string scheme;
    std::string host;
    int port = 0;
    std::string path;
};

static Url parseUrl(const std::string &raw)
{
    Url u;
    size_t pos = raw.find("://");
    if (pos == std::string::npos) throw std::runtime_error("地址缺少 http(s):// 前缀");
    u.scheme = raw.substr(0, pos);
    if (u.scheme != "http" && u.scheme != "https") throw std::runtime_error("只支持 http/https");
    size_t start = pos + 3;
    size_t slash = raw.find('/', start);
    std::string hostport = slash == std::string::npos ? raw.substr(start) : raw.substr(start, slash - start);
    u.path = slash == std::string::npos ? "/" : raw.substr(slash);
    size_t colon = hostport.rfind(':');
    if (colon != std::string::npos && hostport.find(']') == std::string::npos) {
        u.host = hostport.substr(0, colon);
        u.port = atoi(hostport.substr(colon + 1).c_str());
    } else {
        u.host = hostport;
    }
    if (u.port == 0) u.port = u.scheme == "https" ? 443 : 80;
    if (u.host.empty()) throw std::runtime_error("地址缺少主机名");
    return u;
}

struct HttpResp {
    int status = 0;
    std::string body;
};

struct Conn {
    int fd = -1;
    void *ssl = nullptr;
    bool isTls = false;
    std::mutex mu;
    std::atomic<bool> aborted{false};

    ~Conn() { closeAll(); }

    void closeAll()
    {
        std::lock_guard<std::mutex> lock(mu);
        SslApi &api = sslApi();
        if (ssl && api.ok) {
            api.SSL_shutdown(ssl);
            api.SSL_free(ssl);
        }
        ssl = nullptr;
        if (fd >= 0) {
            ::close(fd);
            fd = -1;
        }
    }

    /** 供 stop() 快速打断阻塞中的读：半关掉 socket，read 立刻返回 0。 */
    void abortIo()
    {
        aborted = true;
        std::lock_guard<std::mutex> lock(mu);
        if (fd >= 0) shutdown(fd, SHUT_RDWR);
    }

    int writeAll(const std::string &data)
    {
        size_t sent = 0;
        while (sent < data.size()) {
            int n;
            if (isTls) {
                n = sslApi().SSL_write(ssl, data.data() + sent, (int)(data.size() - sent));
            } else {
                n = (int)::send(fd, data.data() + sent, data.size() - sent, 0);
            }
            if (n <= 0) return -1;
            sent += (size_t)n;
        }
        return 0;
    }

    int readSome(char *buf, int len)
    {
        if (isTls) {
            int n = sslApi().SSL_read(ssl, buf, len);
            if (n <= 0) {
                int e = sslApi().SSL_get_error(ssl, n);
                if (e == 6 /* SSL_ERROR_WANT_READ */ || e == 7 /* WANT_WRITE */) return -2;
            }
            return n;
        }
        ssize_t n = ::recv(fd, buf, (size_t)len, 0);
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) return -2;
        return (int)n;
    }
};

/**
 * 连 TCP。两点必须做对：
 *   1) 优先 IPv4 —— 这台笔的 IPv6 路由是坏的，AF_UNSPEC 先返回 AAAA 会永久卡住握手；
 *   2) 每个地址单独限时，避免某个地址黑洞把整轮拖死。
 */
static int tryFamily(const Url &u, int family, int timeoutMs, std::string &lastErr)
{
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_family = family;
    char portStr[16];
    snprintf(portStr, sizeof(portStr), "%d", u.port);

    struct addrinfo *res = nullptr;
    if (getaddrinfo(u.host.c_str(), portStr, &hints, &res) != 0 || !res) return -1;

    int fd = -1;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        int s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s < 0) continue;
        setNonBlock(s);
        int rc = ::connect(s, ai->ai_addr, ai->ai_addrlen);
        if (rc != 0 && errno == EINPROGRESS) {
            struct pollfd pfd;
            pfd.fd = s;
            pfd.events = POLLOUT;
            int pr = poll(&pfd, 1, timeoutMs);
            if (pr > 0) {
                int err = 0;
                socklen_t elen = sizeof(err);
                getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &elen);
                rc = err == 0 ? 0 : -1;
                if (rc != 0) lastErr = strerror(err);
            } else {
                rc = -1;
                lastErr = "连接超时";
            }
        } else if (rc != 0) {
            lastErr = strerror(errno);
        }
        if (rc == 0) {
            int flags = fcntl(s, F_GETFL, 0);
            if (flags >= 0) fcntl(s, F_SETFL, flags & ~O_NONBLOCK);
            struct timeval tv;
            tv.tv_sec = timeoutMs / 1000;
            tv.tv_usec = (timeoutMs % 1000) * 1000;
            setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
            setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
            fd = s;
            break;
        }
        ::close(s);
    }
    freeaddrinfo(res);
    return fd;
}

static int connectTcp(const Url &u, int timeoutMs)
{
    std::string lastErr;
    /* IPv4 优先（设备上是 AAAA 黑洞），失败再退回全部地址族 */
    int fd = tryFamily(u, AF_INET, timeoutMs, lastErr);
    if (fd >= 0) return fd;
    fd = tryFamily(u, AF_UNSPEC, timeoutMs, lastErr);
    if (fd >= 0) return fd;
    throw std::runtime_error("连接失败: " + (lastErr.empty() ? u.host : lastErr));
}

/* SSL_CTRL_SET_TLSEXT_HOSTNAME = 55, TLSEXT_NAMETYPE_host_name = 0 */
static const int kCtrlSetSni = 55;

/**
 * 发一个 HTTP(S) 请求。整段读取受 deadline 约束；响应必须小（服务端 JSON）。
 * 返回 status 与 body；网络层错误抛异常。
 */
static HttpResp httpRequest(const std::string &urlIn, const std::string &method,
                            const std::vector<std::pair<std::string, std::string>> &headers,
                            const std::string &body, int timeoutMs, Conn *connOut)
{
    Url u = parseUrl(urlIn);
    HttpResp resp;

    Conn *conn = connOut ? connOut : new Conn();
    bool own = connOut == nullptr;
    if (own) {
        conn->fd = connectTcp(u, timeoutMs);
        if (u.scheme == "https") {
            SslApi &api = sslApi();
            if (!api.ok) {
                conn->closeAll();
                throw std::runtime_error(api.err);
            }
            void *ctx = api.SSL_CTX_new(api.TLS_client_method());
            if (!ctx) { conn->closeAll(); throw std::runtime_error("SSL_CTX_new 失败"); }
            /* 强制校验服务端证书：公共服务的 Token 不能走"谁都能冒充"的连接 */
            api.SSL_CTX_set_verify(ctx, 1, nullptr);
            api.SSL_CTX_set_default_verify_paths(ctx);
            conn->ssl = api.SSL_new(ctx);
            /* SSL_CTX 交给 SSL 持有，SSL_free 时释放；这里只是在 ctx 上再引用一次 */
            if (!conn->ssl) {
                api.SSL_CTX_free(ctx);
                conn->closeAll();
                throw std::runtime_error("SSL_new 失败");
            }
            api.SSL_CTX_free(ctx); /* SSL_new 已经持有自己的引用 */
            conn->isTls = true;
            api.SSL_set_fd(conn->ssl, conn->fd);
            if (api.SSL_ctrl) api.SSL_ctrl(conn->ssl, kCtrlSetSni, 0, (void *)u.host.c_str());
            if (api.SSL_connect(conn->ssl) != 1) {
                conn->closeAll();
                throw std::runtime_error("TLS 握手失败（证书不匹配或网络被劫持）");
            }
        }
    }

    std::string req = method + " " + u.path + " HTTP/1.1\r\n";
    req += "Host: " + u.host + (u.port == (u.scheme == "https" ? 443 : 80) ? "" : ":" + std::to_string(u.port)) + "\r\n";
    req += "Connection: close\r\n";
    req += "User-Agent: penagent/0.1\r\n";
    req += "Accept: application/json\r\n";
    for (const auto &h : headers) req += h.first + ": " + h.second + "\r\n";
    if (!body.empty()) req += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    req += "\r\n";
    req += body;

    if (conn->writeAll(req) != 0) {
        if (own) delete conn;
        throw std::runtime_error("发送请求失败");
    }

    std::string raw;
    char buf[4096];
    long long deadline = nowMs() + timeoutMs;
    while (true) {
        if (conn->aborted) break;
        if (nowMs() > deadline) break;
        int n = conn->readSome(buf, sizeof(buf));
        if (n == -2) {
            usleep(2000);
            continue;
        }
        if (n <= 0) break;
        raw.append(buf, (size_t)n);
        if (raw.size() > 1024 * 1024) break; /* 服务端回包不该超过 1MB */
    }

    if (own) delete conn;

    size_t hdrEnd = raw.find("\r\n\r\n");
    if (hdrEnd == std::string::npos) throw std::runtime_error("响应格式异常");
    std::string head = raw.substr(0, hdrEnd);
    std::string payload = raw.substr(hdrEnd + 4);

    size_t sp = head.find(' ');
    if (sp == std::string::npos) throw std::runtime_error("响应状态行异常");
    resp.status = atoi(head.c_str() + sp + 1);

    std::string lower = head;
    for (auto &c : lower) c = (char)tolower((unsigned char)c);

    if (lower.find("transfer-encoding: chunked") != std::string::npos) {
        std::string decoded;
        size_t pos = 0;
        while (pos < payload.size()) {
            size_t eol = payload.find("\r\n", pos);
            if (eol == std::string::npos) break;
            std::string sizeLine = payload.substr(pos, eol - pos);
            size_t semi = sizeLine.find(';');
            if (semi != std::string::npos) sizeLine = sizeLine.substr(0, semi);
            unsigned long len = strtoul(sizeLine.c_str(), nullptr, 16);
            if (len == 0) break;
            size_t chunkStart = eol + 2;
            if (chunkStart + len > payload.size()) {
                decoded += payload.substr(chunkStart);
                break;
            }
            decoded += payload.substr(chunkStart, len);
            pos = chunkStart + len + 2;
        }
        resp.body = decoded;
    } else {
        /* 我们发的是 Connection: close，读到 EOF 就是 body */
        resp.body = payload;
    }
    return resp;
}

/* ============================ 本机配置（binding） ============================ */

struct Binding {
    std::string baseUrl;
    std::string deviceId;
    std::string deviceKey;
    std::string secret;
    std::string code;      /* 6 位控制码：任何人输入它就能控制这台笔 */
    std::string name;
    long long autoUntil = 0;
};

/* 编译期内置的服务地址：JS 侧没传、或本地配置丢了，也能直接工作 */
static const char *kDefaultBase = "https://pen.xiro.qzz.io";

static std::string trimSlash(std::string s)
{
    while (!s.empty() && s.back() == '/') s.pop_back();
    if (s.size() > 8 && s.find("https://") == 0 && s.size() == 8) s = "";
    return s;
}

static Binding parseBinding(const std::string &json)
{
    Binding b;
    b.baseUrl = jsonStr(json, "baseUrl");
    b.deviceId = jsonStr(json, "deviceId");
    b.deviceKey = jsonStr(json, "deviceKey");
    b.secret = jsonStr(json, "secret");
    b.code = jsonStr(json, "code");
    b.name = jsonStr(json, "name");
    b.autoUntil = jsonNum(json, "autoUntil");
    return b;
}

static std::string dumpBinding(const Binding &b)
{
    std::string j = "{";
    j += "\"baseUrl\":\"" + jsonEsc(b.baseUrl) + "\",";
    j += "\"deviceId\":\"" + jsonEsc(b.deviceId) + "\",";
    j += "\"deviceKey\":\"" + jsonEsc(b.deviceKey) + "\",";
    j += "\"secret\":\"" + jsonEsc(b.secret) + "\",";
    j += "\"code\":\"" + jsonEsc(b.code) + "\",";
    j += "\"name\":\"" + jsonEsc(b.name) + "\",";
    j += "\"autoUntil\":" + std::to_string(b.autoUntil);
    j += "}";
    return j;
}

static std::string deviceModel()
{
    std::string model = readTextFile("/sys/firmware/devicetree/base/model");
    if (model.empty()) model = readTextFile("/etc/hostname");
    if (model.empty()) model = "X6 Pro";
    return model;
}

static std::string osVersion()
{
    std::string v = readTextFile("/Version");
    if (!v.empty()) return v;
    std::string osr = readTextFile("/etc/os-release");
    return osr;
}

/* ============================ 签名请求 ============================ */

static HttpResp signedRequest(const Binding &b, const std::string &method, const std::string &path,
                              const std::string &body, int timeoutMs, Conn *connOut)
{
    long long ts = nowMs();
    std::string nonce = randomHex(8);
    std::string bodyHash = sha256Hex(body);
    std::string msg = std::to_string(ts) + "\n" + nonce + "\n" + method + "\n" + path + "\n" + bodyHash;
    std::string sig = hmacSha256Hex(b.deviceKey, msg);

    std::vector<std::pair<std::string, std::string>> headers;
    headers.push_back({"x-pen-device", b.deviceId});
    headers.push_back({"x-pen-ts", std::to_string(ts)});
    headers.push_back({"x-pen-nonce", nonce});
    headers.push_back({"x-pen-sig", sig});
    if (!body.empty()) headers.push_back({"content-type", "application/json"});

    return httpRequest(b.baseUrl + path, method, headers, body, timeoutMs, connOut);
}

/* 从一个 JSON 数组里拆出对象文本：只用于 /poll 这种已知结构。 */
static std::vector<std::string> jsonObjects(const std::string &json, const std::string &arrayKey)
{
    std::vector<std::string> out;
    std::string needle = "\"" + arrayKey + "\":[";
    size_t pos = json.find(needle);
    if (pos == std::string::npos) return out;
    pos += needle.size();
    int depth = 0;
    size_t start = 0;
    bool inStr = false;
    for (size_t i = pos; i < json.size(); i++) {
        char c = json[i];
        if (inStr) {
            if (c == '\\') { i++; continue; }
            if (c == '"') inStr = false;
            continue;
        }
        if (c == '"') { inStr = true; continue; }
        if (c == '{') {
            if (depth == 0) start = i;
            depth++;
            continue;
        }
        if (c == '}') {
            depth--;
            if (depth == 0) out.push_back(json.substr(start, i - start + 1));
            continue;
        }
        if (c == ']' && depth == 0) break;
    }
    return out;
}

/* 前置声明：Worker 的注册线程要用到落盘函数 */
class Worker;
static void saveBindingFile(const Worker &w, const Binding &b);

/* ============================ 后台 worker ============================ */

class Worker {
public:
    std::mutex mu;          /* 保护 binding 与状态快照 */
    Binding binding;
    std::string dataDir;
    std::string baseUrl;    /* 未配对时也有（用户填的服务器地址） */

    std::atomic<bool> running{false};
    std::atomic<long long> autoUntil{0};

    /* 状态快照（写时持锁） */
    std::string stateText = "idle";
    std::string lastError;
    std::string lastCmd;
    std::string lastOutput;
    int lastCode = 0;
    long long lastCmdAt = 0;
    long long completed = 0;
    std::string deviceName;
    /* 后台注册（enroll）状态：绝不在 JS 线程里做网络 */
    std::atomic<bool> enrolling{false};
    std::atomic<bool> enrolled{false};
    std::string enrollError;

    /** 后台注册：立刻返回，真正的 HTTPS 在 worker 线程里做。
     *  JS 侧轮询 binding()/status() 直到 bound 或 error。 */
    void startEnroll(const std::string &dataDirIn)
    {
        if (enrolling.exchange(true)) return;
        {
            std::lock_guard<std::mutex> lock(mu);
            enrollError.clear();
            if (!dataDirIn.empty()) dataDir = dataDirIn;
        }
        std::thread([this, dataDirIn]() {
            std::string err;
            try {
                Binding b;
                std::string baseUrl;
                std::string dir;
                {
                    std::lock_guard<std::mutex> lock(mu);
                    b = binding;
                    baseUrl = baseUrlOf();
                    dir = dataDirIn.empty() ? dataDir : dataDirIn;
                }
                if (baseUrl.empty()) baseUrl = kDefaultBase;
                if (b.secret.empty()) b.secret = randomHex(16);
                std::string model = deviceModel();
                std::string body = "{\"secret\":\"" + jsonEsc(b.secret) + "\",\"name\":\"" +
                                   jsonEsc(model) + "\",\"model\":\"" + jsonEsc(model) + "\"}";
                std::vector<std::pair<std::string, std::string>> headers;
                headers.push_back({"content-type", "application/json"});
                HttpResp resp = httpRequest(baseUrl + "/api/device/register", "POST", headers, body, 20000, nullptr);
                if (resp.status >= 400) throw std::runtime_error("HTTP " + std::to_string(resp.status));
                std::string deviceId = jsonStr(resp.body, "deviceId");
                std::string deviceKey = jsonStr(resp.body, "deviceKey");
                std::string code = jsonStr(resp.body, "code");
                if (deviceId.empty() || deviceKey.empty()) throw std::runtime_error("服务器没有返回设备凭据");
                {
                    std::lock_guard<std::mutex> lock(mu);
                    dataDir = dir;
                    this->baseUrl = baseUrl;
                    binding = b;
                    binding.deviceId = deviceId;
                    binding.deviceKey = deviceKey;
                    binding.code = code;
                    binding.baseUrl = baseUrl;
                    saveBindingFile(*this, binding);
                }
                enrolled.store(true);
            } catch (const std::exception &e) {
                err = e.what();
            } catch (...) {
                err = "未知错误";
            }
            if (!err.empty()) {
                std::lock_guard<std::mutex> lock(mu);
                enrollError = err;
            }
            enrolling.store(false);
        }).detach();
    }

    void start()
    {
        if (running.exchange(true)) return;
        {
            std::lock_guard<std::mutex> lock(mu);
            lastError.clear();
            stateText = "connecting";
        }
        thread = std::thread([this]() { loop(); });
        thread.detach();
    }

    void stop()
    {
        if (!running.exchange(false)) return;
        Conn *c = nullptr;
        {
            std::lock_guard<std::mutex> lock(mu);
            c = activeConn;
        }
        if (c) c->abortIo();
    }

    void setActive(Conn *c)
    {
        std::lock_guard<std::mutex> lock(mu);
        activeConn = c;
    }

    std::string baseUrlOf() { return baseUrl; }
    /* enroll 用到的候选目录：由 JS 传入，这里只记第一款 */
    std::string dataDirCandidatesFirst() { return dataDir; }

    std::string statusJson()
    {
        std::lock_guard<std::mutex> lock(mu);
        std::string j = "{";
        j += "\"running\":" + std::string(running.load() ? "true" : "false") + ",";
        j += "\"state\":\"" + jsonEsc(stateText) + "\",";
        j += "\"lastError\":\"" + jsonEsc(lastError) + "\",";
        j += "\"lastCmd\":\"" + jsonEsc(lastCmd) + "\",";
        j += "\"lastOutput\":\"" + jsonEsc(lastOutput) + "\",";
        j += "\"lastCode\":" + std::to_string(lastCode) + ",";
        j += "\"lastCmdAt\":" + std::to_string(lastCmdAt) + ",";
        j += "\"completed\":" + std::to_string(completed) + ",";
        j += "\"autoUntil\":" + std::to_string(autoUntil.load()) + ",";
        j += "\"bound\":" + std::string(binding.deviceId.empty() ? "false" : "true") + ",";
        j += "\"deviceId\":\"" + jsonEsc(binding.deviceId) + "\",";
        j += "\"baseUrl\":\"" + jsonEsc(baseUrl) + "\"";
        j += "}";
        return j;
    }

private:
    std::thread thread;
    Conn *activeConn = nullptr;
    long long lastBeatAt = 0;
    long long lastAutoSeen = -1;

    void loop()
    {
        while (running.load()) {
            Binding b;
            std::string dir;
            {
                std::lock_guard<std::mutex> lock(mu);
                b = binding;
                dir = dataDir;
            }
            if (b.baseUrl.empty()) {
                std::lock_guard<std::mutex> lock(mu);
                stateText = "error";
                lastError = "未配置服务器地址";
                break;
            }
            if (b.deviceId.empty() || b.deviceKey.empty()) {
                std::lock_guard<std::mutex> lock(mu);
                stateText = "unbound";
                lastError = "设备未绑定";
                break;
            }

            try {
                beatAndPoll(b, dir);
            } catch (const std::exception &e) {
                std::lock_guard<std::mutex> lock(mu);
                stateText = "error";
                lastError = e.what();
                /* 断网时不要空转：等 3 秒再重试 */
                for (int i = 0; i < 30 && running.load(); i++) usleep(100000);
            }
            if (!running.load()) break;
        }
        std::lock_guard<std::mutex> lock(mu);
        if (stateText != "error") stateText = "idle";
    }

    void beatAndPoll(const Binding &b, const std::string &dir)
    {
        long long now = nowMs();
        long long window = autoUntil.load();

        /* 授权窗口变化或距上次心跳超过 30 秒时补一次心跳 */
        if (window != lastAutoSeen || now - lastBeatAt > 30000) {
            std::string body = "{\"autoUntil\":" + std::to_string(window) +
                               ",\"version\":\"0.1.0\",\"model\":\"" + jsonEsc(deviceModel()) + "\"}";
            Conn conn;
            setActive(&conn);
            signedRequest(b, "POST", "/api/device/heartbeat", body, 10000, &conn);
            setActive(nullptr);
            lastBeatAt = now;
            lastAutoSeen = window;
            (void)dir;
        }

        {
            std::lock_guard<std::mutex> lock(mu);
            stateText = "polling";
            lastError.clear();
        }

        Conn conn;
        setActive(&conn);
        HttpResp resp = signedRequest(b, "GET", "/api/device/poll", "", 25000, &conn);
        setActive(nullptr);
        if (resp.status == 401) throw std::runtime_error("设备凭据无效，请重新配对");
        if (resp.status >= 400) throw std::runtime_error("poll 失败: HTTP " + std::to_string(resp.status));

        std::vector<std::string> tasks = jsonObjects(resp.body, "tasks");
        for (const std::string &taskJson : tasks) {
            if (!running.load()) break;
            executeAndReport(b, taskJson);
        }
    }

    void executeAndReport(const Binding &b, const std::string &taskJson)
    {
        std::string id = jsonStr(taskJson, "id");
        std::string cmd = jsonStr(taskJson, "cmd");
        long long timeoutMs = jsonNum(taskJson, "timeoutMs");
        if (timeoutMs <= 0) timeoutMs = 60000;

        {
            std::lock_guard<std::mutex> lock(mu);
            stateText = "executing";
            lastCmd = cmd;
            lastCmdAt = nowMs();
            lastOutput.clear();
        }

        ExecResult r = runShell(cmd, (int)timeoutMs);

        {
            std::lock_guard<std::mutex> lock(mu);
            lastCode = r.code;
            std::string shown = r.stdoutText.empty() ? r.stderrText : r.stdoutText;
            if (shown.size() > 8192) shown = shown.substr(0, 8192) + "\n...[截断]";
            lastOutput = shown;
            completed += 1;
        }

        std::string body = "{";
        body += "\"taskId\":\"" + jsonEsc(id) + "\",";
        body += "\"code\":" + std::to_string(r.code) + ",";
        body += "\"stdout\":\"" + jsonEsc(r.stdoutText) + "\",";
        body += "\"stderr\":\"" + jsonEsc(r.stderrText) + "\",";
        body += "\"elapsedMs\":" + std::to_string(r.elapsedMs);
        body += "}";

        Conn conn;
        setActive(&conn);
        signedRequest(b, "POST", "/api/device/result", body, 20000, &conn);
        setActive(nullptr);
    }
};

static Worker gWorker;

/* ============================ JSAPI ============================ */

static void saveBindingFile(const Worker &w, const Binding &b)
{
    std::string path = w.dataDir.empty() ? std::string() : (w.dataDir + "/binding.json");
    if (path.empty()) return;
    mkdirsOf(path);
    writeFileAtomic(path, dumpBinding(b));
}

static Binding loadBindingFile(const std::string &dataDir)
{
    Binding b;
    if (dataDir.empty()) return b;
    std::string text = readTextFile(dataDir + "/binding.json");
    if (text.empty()) return b;
    return parseBinding(text);
}

class Penctl : public JQPublishObject {
public:
    // binding() -> Promise<JSON 文本>
    void binding(JQAsyncInfo &info)
    {
        try {
            std::lock_guard<std::mutex> lock(gWorker.mu);
            const Binding &b = gWorker.binding;
            std::string j = "{";
            j += "\"bound\":" + std::string(b.deviceId.empty() ? "false" : "true") + ",";
            j += "\"baseUrl\":\"" + jsonEsc(gWorker.baseUrl) + "\",";
            j += "\"deviceId\":\"" + jsonEsc(b.deviceId) + "\",";
            j += "\"deviceName\":\"" + jsonEsc(b.name.empty() ? "词典笔" : b.name) + "\",";
            j += "\"code\":\"" + jsonEsc(b.code) + "\",";
            j += "\"autoUntil\":" + std::to_string(gWorker.autoUntil.load()) + ",";
            j += "\"enrolling\":" + std::string(gWorker.enrolling.load() ? "true" : "false") + ",";
            j += "\"enrollError\":\"" + jsonEsc(gWorker.enrollError) + "\",";
            j += "\"os\":\"" + jsonEsc(osVersion()) + "\"";
            j += "}";
            info.postJSON(j);
        } catch (const std::exception &e) {
            info.postError(e.what());
        }
    }

    // bind(json) -> Promise<JSON>   args: {baseUrl, name, dataDir}
    void bind(JQAsyncInfo &info)
    {
        try {
            if (info.Length() < 1 || !info[0].is_string())
                throw std::runtime_error("usage: bind(json)");
            std::string args = info[0].string_value();
            std::string baseUrl = trimSlash(jsonStr(args, "baseUrl"));
            std::string name = jsonStr(args, "name");
            std::string dataDir = jsonStr(args, "dataDir");
            if (baseUrl.empty()) baseUrl = kDefaultBase;
            if (baseUrl.find("http://") != 0 && baseUrl.find("https://") != 0)
                throw std::runtime_error("baseUrl 必须以 http(s):// 开头");

            std::lock_guard<std::mutex> lock(gWorker.mu);
            gWorker.dataDir = dataDir;
            gWorker.baseUrl = baseUrl;
            Binding b = loadBindingFile(dataDir);
            if (b.secret.empty()) b.secret = randomHex(16);
            b.baseUrl = baseUrl;
            if (!name.empty()) b.name = name;
            if (b.name.empty()) b.name = deviceModel();
            gWorker.binding = b;
            saveBindingFile(gWorker, b);
            info.postJSON(dumpBinding(b));
        } catch (const std::exception &e) {
            info.postError(e.what());
        }
    }

    // restore(json) -> 启动时把已保存的绑定读进内存（dataDir 由 JS 传入）
    void restore(JQAsyncInfo &info)
    {
        try {
            std::string dataDir;
            if (info.Length() > 0 && info[0].is_string()) dataDir = info[0].string_value();
            Binding b = loadBindingFile(dataDir);
            std::lock_guard<std::mutex> lock(gWorker.mu);
            gWorker.dataDir = dataDir;
            gWorker.binding = b;
            gWorker.baseUrl = b.baseUrl.empty() ? kDefaultBase : b.baseUrl;
            /* 授权窗口跟着设备走：App 重启/切后台回来，窗口还在（到期时间由服务器兜底校验） */
            gWorker.autoUntil.store(b.autoUntil > nowMs() ? b.autoUntil : 0);
            std::string j = "{";
            j += "\"bound\":" + std::string(b.deviceId.empty() ? "false" : "true") + ",";
            j += "\"baseUrl\":\"" + jsonEsc(b.baseUrl) + "\",";
            j += "\"deviceId\":\"" + jsonEsc(b.deviceId) + "\"";
            j += "}";
            info.postJSON(j);
        } catch (const std::exception &e) {
            info.postError(e.what());
        }
    }

    // unbind() -> Promise<true>
    void unbind(JQAsyncInfo &info)
    {
        try {
            gWorker.stop();
            std::lock_guard<std::mutex> lock(gWorker.mu);
            gWorker.binding.deviceId.clear();
            gWorker.binding.deviceKey.clear();
            gWorker.binding.code.clear();
            gWorker.binding.autoUntil = 0;
            gWorker.autoUntil.store(0);
            saveBindingFile(gWorker, gWorker.binding);
            info.post(true);
        } catch (const std::exception &e) {
            info.postError(e.what());
        }
    }

    // enroll(json) -> Promise<JSON>  {deviceId, code}
    // args: {dataDir, name}；同一个 secret 永远换回同一个 deviceId 与控制码
    void enroll(JQAsyncInfo &info)
    {
        try {
            std::string args;
            if (info.Length() > 0 && info[0].is_string()) args = info[0].string_value();
            std::string dataDir = jsonStr(args, "dataDir");
            if (dataDir.empty()) {
                std::lock_guard<std::mutex> lock(gWorker.mu);
                dataDir = gWorker.dataDir;
            }
            std::string baseUrl = trimSlash(jsonStr(args, "baseUrl"));
            if (baseUrl.empty()) baseUrl = kDefaultBase;
            {
                std::lock_guard<std::mutex> lock(gWorker.mu);
                gWorker.baseUrl = baseUrl;
            }
            gWorker.startEnroll(dataDir);
            info.postJSON("{\"pending\":true}");
        } catch (const std::exception &e) {
            info.postError(e.what());
        }
    }

    // startAutoUntil(number) -> Promise<true>
    void setAutoUntil(JQAsyncInfo &info)
    {
        try {
            long long ts = info.Length() > 0 && info[0].is_number() ? (long long)info[0].int_value() : 0;
            if (ts < 0) ts = 0;
            long long max = nowMs() + 24LL * 3600 * 1000;
            if (ts > max) ts = max;
            gWorker.autoUntil.store(ts);
            {
                std::lock_guard<std::mutex> lock(gWorker.mu);
                gWorker.binding.autoUntil = ts;
                saveBindingFile(gWorker, gWorker.binding);
            }
            info.post(true);
        } catch (const std::exception &e) {
            info.postError(e.what());
        }
    }

    // start() -> Promise<true>；先 restore 再 start
    void start(JQAsyncInfo &info)
    {
        try {
            gWorker.start();
            info.post(true);
        } catch (const std::exception &e) {
            info.postError(e.what());
        }
    }

    void stop(JQAsyncInfo &info)
    {
        try {
            gWorker.stop();
            info.post(true);
        } catch (const std::exception &e) {
            info.postError(e.what());
        }
    }

    // status() -> Promise<JSON>
    void status(JQAsyncInfo &info)
    {
        try {
            info.postJSON(gWorker.statusJson());
        } catch (const std::exception &e) {
            info.postError(e.what());
        }
    }

    // exec(json) -> Promise<JSON>  {cmd, timeoutMs}：给"手动试跑"用的同步执行
    void exec(JQAsyncInfo &info)
    {
        try {
            if (info.Length() < 1 || !info[0].is_string())
                throw std::runtime_error("usage: exec(json)");
            std::string args = info[0].string_value();
            std::string cmd = jsonStr(args, "cmd");
            long long timeoutMs = jsonNum(args, "timeoutMs");
            if (cmd.empty()) throw std::runtime_error("cmd 不能为空");
            if (timeoutMs <= 0 || timeoutMs > 300000) timeoutMs = 60000;
            ExecResult r = runShell(cmd, (int)timeoutMs);
            std::string j = "{";
            j += "\"code\":" + std::to_string(r.code) + ",";
            j += "\"stdout\":\"" + jsonEsc(r.stdoutText) + "\",";
            j += "\"stderr\":\"" + jsonEsc(r.stderrText) + "\",";
            j += "\"elapsedMs\":" + std::to_string(r.elapsedMs) + ",";
            j += "\"timedOut\":" + std::string(r.timedOut ? "true" : "false");
            j += "}";
            info.postJSON(j);
        } catch (const std::exception &e) {
            info.postError(e.what());
        }
    }

    // info() -> Promise<JSON>
    void info(JQAsyncInfo &info)
    {
        try {
            std::string j = "{";
            j += "\"enrolling\":" + std::string(gWorker.enrolling.load() ? "true" : "false") + ",";
            j += "\"enrollError\":\"" + jsonEsc(gWorker.enrollError) + "\",";
            j += "\"os\":\"" + jsonEsc(osVersion()) + "\",";
            j += "\"arch\":\"aarch64\",";
            j += "\"ssl\":" + std::string(sslApi().ok ? "true" : "false");
            j += "}";
            info.postJSON(j);
        } catch (const std::exception &e) {
            info.postError(e.what());
        }
    }
};

static JSValue createPenctl(JQModuleEnv *env)
{
    JQFunctionTemplateRef tpl = JQFunctionTemplate::New(env, "Penctl");
    tpl->InstanceTemplate()->setObjectCreator([]() { return new Penctl(); });
    tpl->SetProtoMethodPromise("binding", &Penctl::binding);
    tpl->SetProtoMethodPromise("bind", &Penctl::bind);
    tpl->SetProtoMethodPromise("restore", &Penctl::restore);
    tpl->SetProtoMethodPromise("unbind", &Penctl::unbind);
    tpl->SetProtoMethodPromise("enroll", &Penctl::enroll);
    tpl->SetProtoMethodPromise("setAutoUntil", &Penctl::setAutoUntil);
    tpl->SetProtoMethodPromise("start", &Penctl::start);
    tpl->SetProtoMethodPromise("stop", &Penctl::stop);
    tpl->SetProtoMethodPromise("status", &Penctl::status);
    tpl->SetProtoMethodPromise("exec", &Penctl::exec);
    tpl->SetProtoMethodPromise("info", &Penctl::info);
    return tpl->CallConstructor();
}

static std::vector<std::string> exportList = {"Penctl"};

static int module_init(JSContext *ctx, JSModuleDef *m)
{
    auto env = JQModuleEnv::CreateModule(ctx, m, "penctl");
    env->setModuleExport("Penctl", createPenctl(env.get()));
    env->setModuleExportDone(JS_UNDEFINED, exportList);
    return 0;
}

DEF_MODULE_LOAD_FUNC_EXPORT(penctl, module_init, exportList)

extern "C" JQUICK_EXPORT void custom_init_jsapis()
{
    registerCModuleLoader("penctl", &penctl_module_load);
}
