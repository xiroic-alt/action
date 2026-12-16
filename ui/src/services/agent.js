// CodeWhale 网关 v4 客户端：异步任务 + 轮询 + 工作区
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
    workspace: params.workspace || undefined
  })
  const raw = await bilinet.httpPostAsync(cfg.url + '/v1/task', body, 30, headers(cfg))
  const data = JSON.parse(raw)
  if (!data || !data.id) throw new Error('网关未返回任务号')
  return data.id
}

export async function pollTask(cfg, id, from) {
  const raw = await bilinet.httpGetAsync(
    cfg.url + '/v1/task?id=' + encodeURIComponent(id) + '&from=' + (from || 0),
    20, ['Authorization: Bearer ' + cfg.token])
  return JSON.parse(raw)
}

export async function stopTask(cfg, id) {
  try {
    await bilinet.execAsync('curl -sS -m 5 -X DELETE ' + "'" + cfg.url + '/v1/task?id=' + id + "'" +
      ' -H ' + "'" + 'Authorization: Bearer ' + cfg.token + "'")
  } catch (e) {}
}

export async function listModels(cfg) {
  const raw = await bilinet.httpGetAsync(cfg.url + '/v1/models', 15, ['Authorization: Bearer ' + cfg.token])
  return JSON.parse(raw)
}

export async function listTasks(cfg, archived) {
  const raw = await bilinet.httpGetAsync(cfg.url + '/v1/tasks?archived=' + encodeURIComponent(archived || '0'), 15,
    ['Authorization: Bearer ' + cfg.token])
  return JSON.parse(raw)
}

export async function archiveTask(cfg, id, archived) {
  const raw = await bilinet.httpPostAsync(cfg.url + '/v1/tasks/archive',
    JSON.stringify({ id: id, archived: archived !== false }), 15,
    ['Content-Type: application/json', 'Authorization: Bearer ' + cfg.token])
  return JSON.parse(raw)
}

export async function deleteTask(cfg, id) {
  try {
    await bilinet.execAsync('curl -sS -m 5 -X DELETE ' + "'" + cfg.url + '/v1/tasks/item?id=' + id + "'" +
      ' -H ' + "'" + 'Authorization: Bearer ' + cfg.token + "'")
  } catch (e) {}
  return { ok: true }
}

export async function listWorkspaces(cfg) {
  const raw = await bilinet.httpGetAsync(cfg.url + '/v1/workspaces', 15, ['Authorization: Bearer ' + cfg.token])
  return JSON.parse(raw)
}

export async function createWorkspace(cfg, name) {
  const raw = await bilinet.httpPostAsync(cfg.url + '/v1/workspaces', JSON.stringify({ name: name }), 15,
    headers(cfg))
  return JSON.parse(raw)
}

export async function listWorkspace(cfg, ws, rel) {
  const raw = await bilinet.httpGetAsync(
    cfg.url + '/v1/workspace?ws=' + encodeURIComponent(ws || '') + '&path=' + encodeURIComponent(rel || '.'),
    15, ['Authorization: Bearer ' + cfg.token])
  return JSON.parse(raw)
}

export async function readFile(cfg, ws, rel) {
  const raw = await bilinet.httpGetAsync(
    cfg.url + '/v1/file?ws=' + encodeURIComponent(ws || '') + '&path=' + encodeURIComponent(rel),
    15, ['Authorization: Bearer ' + cfg.token])
  return JSON.parse(raw)
}

// ---- 笔端执行 ----
export async function setPenMode(cfg, mode) {
  const raw = await bilinet.httpPostAsync(cfg.url + '/v1/pen/state', JSON.stringify({ mode: mode }), 15,
    ['Content-Type: application/json', 'Authorization: Bearer ' + cfg.token])
  return JSON.parse(raw)
}

export async function penPoll(cfg, wait) {
  const raw = await bilinet.httpGetAsync(cfg.url + '/v1/pen/poll?wait=' + (wait || 0), 20,
    ['Authorization: Bearer ' + cfg.token])
  return JSON.parse(raw)
}

export async function penResult(cfg, id, out, code) {
  const raw = await bilinet.httpPostAsync(cfg.url + '/v1/pen/result',
    JSON.stringify({ id: id, out: String(out || '').slice(0, 60000), code: code || 0 }), 20,
    ['Content-Type: application/json', 'Authorization: Bearer ' + cfg.token])
  return JSON.parse(raw)
}

export async function penHistory(cfg) {
  const raw = await bilinet.httpGetAsync(cfg.url + '/v1/pen/history', 15,
    ['Authorization: Bearer ' + cfg.token])
  return JSON.parse(raw)
}

export async function clearTasks(cfg) {
  try {
    await bilinet.execAsync('curl -sS -m 5 -X DELETE ' + "'" + cfg.url + '/v1/tasks' + "'" +
      ' -H ' + "'" + 'Authorization: Bearer ' + cfg.token + "'")
  } catch (e) {}
}

export async function listSessions(cfg) {
  const raw = await bilinet.httpGetAsync(cfg.url + '/v1/sessions', 15,
    ['Authorization: Bearer ' + cfg.token])
  return JSON.parse(raw)
}
