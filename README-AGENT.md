# 词典笔 CodeWhale Agent 客户端

从 `miniapp` 分支派生的小程序（appid `8001865309000003`），把服务器上的 CodeWhale
编程 Agent 搬到词典笔上：输入任务 → 看它边跑边输出 → 需要时看工作区文件。

## 架构

```
笔（本小程序）  --HTTP/Bearer-->  frp/直连   -->  deepseek-gw (127.0.0.1:7890)
                                                   |
                                                   +--> codewhale exec (stream-json)
                                                   +--> /srv/agent-ws 工作区
```

网关只监听回环，笔端填 `http://42.193.19.55:31966`（隧道）或公网直连地址，
`Authorization: Bearer <AGENT_TOKEN>`。

## 网关接口（v3）

| 方法 | 路径 | 说明 |
|---|---|---|
| POST | `/v1/task` | `{task, model?, permission?, reasoning?, resume?}` → `{id}` |
| GET | `/v1/task?id=&from=` | 轮询：`status/text/tools/seq/events/exitCode/sessionId/meta` |
| DELETE | `/v1/task?id=` | 结束任务（SIGKILL 子进程） |
| GET | `/v1/tasks` | 最近 20 个任务摘要 |
| GET | `/v1/workspace?path=` | 列目录（限定 `/srv/agent-ws`） |
| GET | `/v1/file?path=` | 读文本文件（≤512KB，返回前 16KB） |
| GET | `/v1/models` | 可用模型 / 权限模式 / 沙盒说明 |
| POST | `/v1/run` | 兼容旧版：同步 SSE |

笔端每 700ms 轮询一次增量显示；`status=done|failed` 后停止。

## 小程序侧

| 文件 | 作用 |
|---|---|
| `ui/src/app.js` | `$falcon.App` 生命周期 |
| `ui/src/pages/index/index.vue` | 状态条 / 输出滚动区 / 输入栏 / 设置 / 任务历史 / 工作区 |
| `ui/src/services/agent.js` | 网关客户端（建任务、轮询、停止、列表、读文件） |
| `ui/src/services/cfg.js` | `/userdisk/agent/cfg.json`：地址、令牌、模型、权限、上次会话 |
| `ui/src/services/native.js` | 原生模块 `bilinet`（curl 封装与文件读写） |

配置示例：

```json
{"url":"http://42.193.19.55:31966","token":"<64 位>","model":"","permission":"auto","timeout":600}
```

调试用 `smoke` 字段：填一段任务文本，启动后 1.2 秒自动发出，便于远程验证链路。

## 输入法

当前用固件的系统输入法（点输入框即弹原生键盘）。Ztai 的 Rime 键盘
（`libjsapi_bridge_x7.so`，静态集成 librime）已确认可下载且依赖齐全
（libcurl/libsqlite3/libstdc++），后续作为可选后端接入：

1. 把 `.so` 放进 `ui/libs` 并随 AMR 打包；
2. `require` 其 QuickJS 模块，调用 `imeStartSession/imeCommitComposition` 等接口；
3. 首启下载 Rime 词库（Ztai 的 `rime/package.json` 方案，30MB+）；
4. 键盘页参考 Ztai `ui/src/pages/tools/keyboard.vue`，并保留系统键盘回退。

## 构建

推送到 `feat/pen-agent-client` 分支即触发 `.github/workflows/build.yml`，
产物为 `ui/8001865309000003.<版本>.amr`，用 `miniapp_cli install` 安装。
