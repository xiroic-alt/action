# PenAgent · 词典笔远程执行网关

用一句大白话说清楚：**在词典笔上点一个时长，然后任何 AI 工具就能在这台笔上跑 shell 命令，期间不逐条确认；时间一到或者你一离开，权限立刻收回。**

整套东西分三块，各管一件事：

| 组件 | 位置 | 职责 |
|---|---|---|
| `server/` | 服务器（Node 20，零 npm 依赖） | 账号、控制码、授权窗口、命令派发、审计、MCP 接口 |
| `ui/` | 词典笔（Falcon / Vue2 小程序） | 显示控制码、**设置授权时长**、展示执行结果 |
| `native/` | 词典笔（`libjsapi_penctl.so`） | 真正执行 shell、HTTPS 请求、签名、后台 worker 线程 |

网页端只做「连接 + 授权 + 审计」，不参与执行；AI 想控制笔，走 MCP 或 REST 接口。

---

## 1. 它是怎么运转的

```
       ① 笔上显示 6 位控制码                 ② 网页输入控制码完成绑定
  笔 ──────────────────────────► 服务器 ◄────────────────────────────── 人
   │                                │
   │ ③ 人在笔上选「授权 1 小时」      │  ④ AI 工具带着令牌调用 MCP run_shell
   │    → 心跳上报 autoUntil         │     服务器判断：窗口内？→ 直接下发
   │                                │
   │ ⑤ 设备长轮询拿到命令 → 本机执行 ─┘
   │ ⑥ 结果回传 → 网页与审计里都能看到
```

关键点只有一条：**是否免确认，由笔上那个授权窗口决定**，不是由 AI、也不是由网页决定。
窗口外的命令会被服务器直接拒绝（`409 not_authorized`），不会挂着等你点。

---

## 2. 部署（服务器）

一次装好，之后 `git pull` + 重启即可。

```bash
# 1) 代码放到服务器
git clone -b feat/penagent https://github.com/xiroic-alt/action.git penagent
cd penagent

# 2) 安装（systemd + 专用用户 + 资源配额；会生成随机邀请码和管理口令）
sudo ./deploy/install.sh

# 3) 反向代理：宝塔面板站点 pen.xiro.qzz.io → 配置文件里贴 deploy/nginx-penagent.conf
#    HTTPS 在面板 SSL 页申请证书，本服务只监听 127.0.0.1:8730

# 4) 验证
curl https://pen.xiro.qzz.io/health
```

资源占用（`penagent.service` 里写死，不会抢占宿主机）：
`CPUQuota=50%`、`MemoryMax=256M`、审计日志 4MB × 4 份轮转、任务表最多 600 条且 6 小时淘汰。

### 配置项（`/etc/penagent.env`）

| 变量 | 默认 | 说明 |
|---|---|---|
| `PENAGENT_SIGNUP` | `invite` | `invite` 需邀请码 / `open` 开放注册 / `closed` 停止注册 |
| `PENAGENT_INVITE_CODE` | 安装时随机 | 注册邀请码 |
| `PENAGENT_ADMIN_TOKEN` | 安装时随机 | 运维口令（当前版本仅记录，用于后续管理员接口） |
| `PENAGENT_PAIR_TTL_SEC` | `300` | 控制码有效期 |
| `PENAGENT_CMD_TIMEOUT_MS` | `60000` | 单条命令超时（设备端同时强制） |
| `PENAGENT_MAX_OUTPUT` | `65536` | 单条命令输出上限 |
| `PENAGENT_POLL_HOLD_MS` | `20000` | 设备长轮询挂起时长（反代读超时要更大） |

---

## 3. 用起来（人）

1. **笔端**：打开「PenAgent 遥控」→ 设置里填 `https://pen.xiro.qzz.io` → 回首页点「获取控制码」。
2. **网页**：打开 `https://pen.xiro.qzz.io` → 注册（要邀请码）→ 输入那 6 位数字 → 设备出现。
3. **授权**：在笔上点「15 分钟 / 1 小时 / 8 小时」或填自定义分钟数。
   页面上也会显示剩余时间，可随时「立即收回」。
4. **让 AI 干活**：在网页「访问令牌」里生成一个 `pa_xxx`，把它填进支持 MCP 的 AI 工具：

   ```json
   { "mcpServers": { "penagent": {
       "url": "https://pen.xiro.qzz.io/mcp",
       "headers": { "Authorization": "Bearer pa_你生成的令牌" }
   } } }
   ```

5. **收工**：点「立即收回授权」，或者直接把小程序切到后台（会自动收回）。

### 授权意味着什么

授权期间，**任何拿到你令牌的 AI 都能在这台笔上执行任意命令**：删文件、改系统配置、重启设备都在其中。
所以：

- 只在真的要用时开，开完就收；笔切后台会自动收回。
- 令牌按用途分开建，用完就撤销，别到处贴。
- 授权上限 24 小时（代码里钳死），留不出长期后门。

---

## 4. 编译词典笔端

仓库不提交 `.so` 与 `.amr`，全部由 GitHub Actions 交叉编译：

- `scripts/build-native.sh`：用 Buildroot aarch64 工具链编译 `libjsapi_penctl.so`，
  校验架构、导出符号、`GLIBC ≤ 2.29` / `GLIBCXX ≤ 3.4.25`。
- `.github/workflows/build.yml`：`server-test`（语法 + 端到端冒烟）→ `build-native` → `build-amr` → 打 Release。

装到笔上：

```bash
adb push app.amr /tmp/app.amr         # 或 scp -P 2222
adb shell miniapp_cli install /tmp/app.amr   # 必须返回 {"ret": 0}
adb shell miniapp_cli start 8001865309000002 index
```

---

## 5. 接口一览

| 方法 | 路径 | 谁用 |
|---|---|---|
| `POST` | `/api/auth/register` `/login` `/logout` | 网页 |
| `POST` | `/api/pairs/approve` | 网页输入控制码 |
| `POST` | `/api/devices/:id/authorize` | 网页开启/收回授权 |
| `POST` | `/api/tasks` | 网页手动执行命令 |
| `POST` | `/api/device/pair/new`、`GET /api/device/pair/status` | 笔（无需签名） |
| `GET` | `/api/device/poll` | 笔（HMAC 签名，长轮询） |
| `POST` | `/api/device/result` `/api/device/heartbeat` | 笔（HMAC 签名） |
| `POST` | `/mcp` | AI 工具（MCP，Bearer 令牌） |
| `POST` | `/v1/devices/:id/exec` | AI 工具（REST，Bearer 令牌） |

设备签名：`HMAC-SHA256(key, ts \n nonce \n METHOD \n path \n sha256(body))`，
时间窗 5 分钟 + nonce 去重，密钥只在笔上与服务器 `state.json`（0600）。

给 AI 用的详细说明见 [docs/AI-AGENT.md](docs/AI-AGENT.md)；安全模型见 [docs/SECURITY.md](docs/SECURITY.md)。

---

## 6. 已知边界

- 只支持 Buildroot 系固件（X6 Pro / X3S 等同源机型），其它平台要自己换工具链与 JSAPI 头文件。
- 设备端只走 HTTPS；服务器上的 `libssl` 缺失时笔会直接报错，不会静默降级成明文。
- 当前没有命令白名单：**设计上就是"授权即全权"**。想收紧就在 `server/src/policy.js` 里改分级，
  把高危命令改成「窗口内也拒绝」。
- 单进程内存存储：任务与 SSE 都在内存，重启后历史清空（审计日志保留）。
