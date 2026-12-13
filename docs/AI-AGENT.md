# PenAgent 接入说明（给 AI / Agent 读）

本文件是给自动化 Agent 的**操作手册**，不是给人看的宣传页。
读完你应该能独立完成：列出设备 → 判断是否可执行 → 执行 shell → 取结果 → 解读错误。

---

## 0. 一句话能力

你可以通过 MCP 或 REST，在一台（或多台）词典笔上执行 shell 命令，拿回 stdout/stderr/退出码。
命令真的在那台设备上以它的权限运行，不是模拟。

**前置条件**：设备必须在「授权窗口」内。窗口由人类在设备上亲手设置，你不能自己开。

---

## 1. 认证

所有请求带：

```
Authorization: Bearer pa_<令牌>
```

令牌由账号在网页「访问令牌」里生成，只显示一次。令牌属于某个账号，只能操作该账号名下的设备。
令牌失效/撤销后返回 `401`，**不要重试**，把情况报告给人。

---

## 2. 两个入口（二选一）

### 2.1 MCP（推荐，Streamable HTTP）

- Endpoint：`POST https://pen.xiro.qzz.io/mcp`
- Content-Type：`application/json`
- 协议：JSON-RPC 2.0，`protocolVersion: "2024-11-05"`，只实现 `tools` 能力
- 支持批量（数组）请求；`notifications/*` 返回 `202`

一次完整会话说白了就三步：

```json
{"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2024-11-05","capabilities":{},"clientInfo":{"name":"my-agent","version":"1.0"}}}
{"jsonrpc":"2.0","method":"notifications/initialized"}
{"jsonrpc":"2.0","id":2,"method":"tools/list"}
```

### 2.2 REST（MCP 客户端不方便时）

| 方法 | 路径 | 说明 |
|---|---|---|
| `GET` | `/v1/devices` | 设备列表 |
| `POST` | `/v1/devices/{device_id}/exec` | 执行命令 |
| `GET` | `/v1/tasks/{task_id}` | 查任务 |
| `POST` | `/v1/tasks/{task_id}/cancel` | 取消任务 |

---

## 3. 工具清单

### `list_devices`

无参数。返回：

```json
{
  "devices": [{
    "id": "pen_1a2b3c4d5e6f",
    "name": "Melon_pro-3562",
    "model": "Melon_pro-3562",
    "online": true,
    "lastSeenAt": 1797123456789,
    "autoUntil": 1797127056789,     // 授权到期时间（ms），0 = 未授权
    "autoRemainingSec": 1800
  }],
  "limits": { "timeoutSec": 60, "maxOutputKb": 64 }
}
```

判断顺序：`online == true` → 再看 `autoRemainingSec > 0`。两者都满足才能执行。

### `run_shell`

| 参数 | 类型 | 必填 | 说明 |
|---|---|---|---|
| `device_id` | string | 是 | 来自 `list_devices` |
| `command` | string | 是 | 要执行的 shell 命令，≤ 4000 字符 |
| `timeout_seconds` | number | 否 | 等结果的最长秒数，默认 65，上限 300 |
| `wait` | boolean | 否 | `false` 只返回 `task_id`，之后用 `get_task` 取 |
| `force` | boolean | 否 | 设备不在窗口内时强制执行。**默认不要用**，会绕过人类授权 |

成功返回：

```json
{
  "id": "t_9f8e7d6c5b4a",
  "state": "done",
  "cmd": "uname -a",
  "result": {
    "code": 0,
    "stdout": "Linux ... aarch64 GNU/Linux\n",
    "stderr": "",
    "elapsedMs": 14,
    "truncated": false
  }
}
```

未授权返回（**不是错误，是正常业务结果**）：

```json
{"error":"not_authorized","message":"设备不在授权时间内，命令未执行。请让用户在词典笔上设置授权时长后重试。","device_id":"pen_..."}
```

### `get_task` / `cancel_task`

`{"task_id": "t_..."}`。任务状态：`queued` → `running` → `done` / `failed` / `canceled`。

### `list_audit`

`{"limit": 50}`；返回该账号相关的最近审计（谁、什么时候、跑了什么、退出码）。

---

## 4. 错误与应对

| 现象 | 含义 | 你该做什么 |
|---|---|---|
| `401` | 令牌无效/已撤销 | 停止，报告人重新生成令牌 |
| `403` | 设备不属于该令牌账号 | 用 `list_devices` 重新取 id，别猜 |
| `409 not_authorized` | 设备不在授权窗口 | 告诉人去笔上开授权；**不要**自动加 `force` |
| `404 设备不存在` | id 写错 | 重新 `list_devices` |
| `result.code == 124` | 命令超时被整组 SIGKILL | 缩小范围、加 `timeout_seconds` 或后台化 |
| `state == "running"` 且 `waiting` | 设备还没回报 | 隔几秒 `get_task`，别原地重发同一条命令 |
| `result.truncated == true` | 输出超过 64KB | 让命令自己聚合（`| tail -n 50`、`grep -c`） |

---

## 5. 设备环境（写命令前先知道这些）

- 系统：Buildroot Linux / aarch64 / glibc 2.29 / 4×Cortex-A35，内存不到 1GB。
- 有 `busybox` 工具集、`/bin/sh`（不是 bash 的完整特性；`set -o pipefail` 不可用）。
- 常见路径：应用数据在 `$dataDir`；`/usr/bin/miniapp_cli` 管理小程序。
- 不要跑：`reboot`、`mkfs`、`dd of=/dev/*`、改 `/etc` 下系统文件 —— 会变砖，没有恢复通道。
- 输出可能含中文字符，按 UTF-8 处理。

---

## 6. 行为准则（重要）

1. **先看授权，再发命令**：`autoRemainingSec == 0` 就直接告诉人，不要试探性执行。
2. **一条命令一件事**：设备是低配 Linux，长任务要 `nohup ... &` 并立刻返回。
3. **默认不改系统**：只读命令（`cat`/`ls`/`ps`/`uname`/`df`）无需额外解释；写操作要说明意图再执行。
4. **不做无限重试**：同一命令最多重试一次，仍失败就换思路或问人。
5. **合并输出**：一次 `run_shell` 只拿 64KB，批量取信息用一条命令加 `sed -n '/x/p'` 过滤。
6. **别尝试开授权**：没有对应工具，也不该有。授权只能由人完成。

---

## 7. 最小可用示例（curl）

```bash
TOKEN=pa_xxx
BASE=https://pen.xiro.qzz.io

# 列设备
curl -s -H "Authorization: Bearer $TOKEN" $BASE/v1/devices

# 执行
curl -s -X POST $BASE/v1/devices/pen_xxx/exec \
  -H "Authorization: Bearer $TOKEN" -H 'content-type: application/json' \
  -d '{"command":"uname -a && df -h /"}'
```
