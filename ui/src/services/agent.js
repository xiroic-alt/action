// CodeWhale 网关 v2：异步任务 + 轮询，做到边生成边显示
// POST /v1/task  {task, model, permission, resume} -> {id}
// GET  /v1/task?id=&from=  -> {status, text, tools, seq, events, exitCode, sessionId, meta}
// DELETE /v1/task?id=      -> 结束任务
import { bilinet } from './native.js'

function headers(cfg) {
  return ['Content-Type: application/json', 'Authorization: Bearer ' + cfg.token]
}

export async function startTask(cfg, params) {
  if (!cfg || !cfg.url) throw new Error('未配置网关地址')
  if (!cfg.token) throw new Error('未配置访问令牌')
  const body = JSON.stringify({
    task: String(params.task || ''),
    model: params.model || undefined,
    permission: params.permission || undefined,
    reasoning: params.reasoning || undefined,
    resume: params.resume || undefined,
  })
  const raw = await bilinet.httpPostAsync(cfg.url + '/v1/task', body, 30, headers(cfg))
  const data = JSON.parse(raw)
  if (!data || !data.id) throw new Error('网关未返回任务号')
  return data.id
}

export async function pollTask(cfg, id, from) {
  const raw = await bilinet.httpGetAsync(
    cfg.url + '/v1/task?id=' + encodeURIComponent(id) + '&from=' + (from || 0),
    20,
    ['Authorization: Bearer ' + cfg.token]
  )
  return JSON.parse(raw)
}

export async function stopTask(cfg, id) {
  try {
    await bilinet.exec('curl -sS -m 5 -X DELETE ' + "'" + cfg.url + '/v1/task?id=' + id + "'" +
      ' -H ' + "'" + 'Authorization: Bearer ' + cfg.token + "'")
  } catch (e) {
    // 忽略：网关侧也会在连接断开后回收
  }
}

export async function listModels(cfg) {
  const raw = await bilinet.httpGetAsync(cfg.url + '/v1/models', 15, ['Authorization: Bearer ' + cfg.token])
  return JSON.parse(raw)
}

export async function listTasks(cfg) {
  const raw = await bilinet.httpGetAsync(cfg.url + '/v1/tasks', 15, ['Authorization: Bearer ' + cfg.token])
  return JSON.parse(raw)
}

export async function listWorkspace(cfg, rel) {
  const raw = await bilinet.httpGetAsync(
    cfg.url + '/v1/workspace?path=' + encodeURIComponent(rel || '.'),
    15, ['Authorization: Bearer ' + cfg.token]
  )
  return JSON.parse(raw)
}

export async function readFile(cfg, rel) {
  const raw = await bilinet.httpGetAsync(
    cfg.url + '/v1/file?path=' + encodeURIComponent(rel),
    15, ['Authorization: Bearer ' + cfg.token]
  )
  return JSON.parse(raw)
}
