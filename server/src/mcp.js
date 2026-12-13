import { HttpError, sendJson } from './http.js'
import { config } from './config.js'
import { audit } from './store.js'
import {
  listDevices, getDevice, submitTask, approveTask, cancelTask,
  waitTask, listTasks, getTaskForUser
} from './agent.js'

/**
 * MCP（Model Context Protocol）服务器：走「Streamable HTTP」的最小实现。
 * 目的很明确——任何支持 MCP 的 AI 客户端（Claude Desktop / Cursor / 自研 Agent）
 * 填一个 URL + Bearer 令牌，就能把词典笔当成一个可执行 shell 的工具来用。
 *
 * 只实现 tools 能力：initialize / notifications/initialized / tools/list / tools/call / ping。
 */

const PROTOCOL_VERSION = '2024-11-05'

const TOOLS = [
  {
    name: 'list_devices',
    description: '列出当前令牌账号下的词典笔设备，含在线状态与最后心跳时间。device_id 从这里取。',
    inputSchema: { type: 'object', properties: {}, additionalProperties: false }
  },
  {
    name: 'run_shell',
    description:
      '在指定词典笔上执行一条 shell 命令并返回 stdout/stderr/退出码。' +
      '只要设备处于用户设置的授权时间内就直接执行，无需逐条确认；不在授权窗口内会返回错误码 not_authorized。' +
      '命令输出上限 64KB，默认超时 60 秒。',
    inputSchema: {
      type: 'object',
      properties: {
        device_id: { type: 'string', description: '设备 id，来自 list_devices' },
        command: { type: 'string', description: '要执行的 shell 命令' },
        timeout_seconds: { type: 'number', description: '等待结果的最长时间，默认 65 秒' },
        wait: { type: 'boolean', description: 'false 时只返回任务 id，稍后用 get_task 取结果，默认 true' },
        force: { type: 'boolean', description: '设备不在授权窗口内时仍强制执行（危险，默认 false）' }
      },
      required: ['device_id', 'command'],
      additionalProperties: false
    }
  },
  {
    name: 'get_task',
    description: '查询任务状态与结果。',
    inputSchema: {
      type: 'object',
      properties: { task_id: { type: 'string' } },
      required: ['task_id'],
      additionalProperties: false
    }
  },
  {
    name: 'cancel_task',
    description: '取消一个尚未完成的任务。',
    inputSchema: {
      type: 'object',
      properties: { task_id: { type: 'string' } },
      required: ['task_id'],
      additionalProperties: false
    }
  },
  {
    name: 'list_audit',
    description: '读取最近的审计记录（命令、结果摘要、登录事件），用于复核 AI 做过什么。',
    inputSchema: {
      type: 'object',
      properties: { limit: { type: 'number', description: '条数，默认 50，最多 200' } },
      additionalProperties: false
    }
  }
]

function bodyOf(ctx) {
  if (!ctx.raw || ctx.raw.length === 0) return {}
  return JSON.parse(ctx.raw.toString('utf8'))
}

const text = (payload) => ({
  content: [{ type: 'text', text: typeof payload === 'string' ? payload : JSON.stringify(payload, null, 2) }]
})

const fail = (message) => ({ content: [{ type: 'text', text: message }], isError: true })

function resolveDevice(user, admin, deviceId) {
  const device = getDevice(deviceId)
  if (!device) throw new HttpError(404, `设备不存在: ${deviceId}`)
  if (!admin && device.ownerId !== user.id) throw new HttpError(403, '该设备不属于当前账号')
  return device
}

async function callTool(ctx, user, admin, name, args = {}) {
  switch (name) {
    case 'list_devices': {
      const devices = listDevices({ userId: user.id, isAdmin: admin })
      return text({ devices, limits: config.deviceHints })
    }
    case 'run_shell': {
      const device = resolveDevice(user, admin, String(args.device_id || ''))
      let task
      try {
        task = submitTask({
          device,
          cmd: args.command,
          origin: 'mcp',
          force: args.force === true,
          actor: `token:${user.id}`
        })
      } catch (err) {
        if (err.code === 'not_authorized') {
          return text({
            error: 'not_authorized',
            message: '设备不在授权时间内，命令未执行。请让用户在词典笔上设置授权时长后重试。',
            device_id: device.id
          })
        }
        throw err
      }
      if (args.wait === false) return text({ task_id: task.id, state: task.state })
      const done = await waitTask(task.id, Math.min(Number(args.timeout_seconds) || 0, 300) * 1000 || undefined)
      return text(done)
    }
    case 'get_task': {
      const task = getTaskForUser(String(args.task_id || ''), user.id, admin)
      if (!task) return fail('任务不存在')
      return text(task)
    }
    case 'cancel_task': {
      return text(cancelTask(String(args.task_id || ''), user, admin))
    }
    case 'list_audit': {
      const limit = Math.min(Number(args.limit) || 50, 200)
      const entries = audit.tail(limit * 2).filter((e) => admin || e.ownerId === user.id).slice(-limit)
      return text({ entries })
    }
    default:
      return fail(`未知工具: ${name}`)
  }
}

async function handleRpc(ctx, user, admin, message) {
  const id = message.id ?? null
  const method = message.method || ''
  if (method === 'initialize') {
    return {
      jsonrpc: '2.0',
      id,
      result: {
        protocolVersion: PROTOCOL_VERSION,
        capabilities: { tools: { listChanged: false } },
        serverInfo: { name: 'penagent', version: '0.1.0' },
        instructions:
          'PenAgent 把词典笔暴露成可执行 shell 的工具。先 list_devices 拿 device_id，再 run_shell。' +
          '中高危命令会挂起等人工批准；命令输出上限 64KB。'
      }
    }
  }
  if (method === 'ping') return { jsonrpc: '2.0', id, result: {} }
  if (method === 'tools/list') return { jsonrpc: '2.0', id, result: { tools: TOOLS } }
  if (method === 'tools/call') {
    const name = message.params?.name || ''
    const args = message.params?.arguments || {}
    try {
      const result = await callTool(ctx, user, admin, name, args)
      return { jsonrpc: '2.0', id, result }
    } catch (err) {
      return { jsonrpc: '2.0', id, result: fail(err.message || String(err)) }
    }
  }
  if (method.startsWith('notifications/')) return null
  return { jsonrpc: '2.0', id, error: { code: -32601, message: `未知方法: ${method}` } }
}

export function registerMcpTools(router, { requireUser, isAdmin }) {
  /* ---- MCP 端点 ---- */
  router.post('/mcp', async (ctx) => {
    const user = requireUser(ctx.req)
    const admin = isAdmin(user)
    const body = bodyOf(ctx)
    const messages = Array.isArray(body) ? body : [body]
    const replies = []
    for (const message of messages) {
      const reply = await handleRpc(ctx, user, admin, message)
      if (reply) replies.push(reply)
    }
    if (!replies.length) {
      ctx.res.writeHead(202, { 'content-type': 'application/json' })
      ctx.res.end('{}')
      ctx.handled = true
      return
    }
    ctx.res.setHeader('mcp-session-id', `s_${user.id.slice(2, 10)}`)
    sendJson(ctx.res, 200, Array.isArray(body) ? replies : replies[0])
  })

  /* ---- 给不实现 MCP 的 AI 工具用的 REST 接口 ---- */

  router.get('/v1/devices', async (ctx) => {
    const user = requireUser(ctx.req)
    sendJson(ctx.res, 200, { devices: listDevices({ userId: user.id, isAdmin: isAdmin(user) }) })
  })

  router.post('/v1/devices/:id/exec', async (ctx) => {
    const user = requireUser(ctx.req)
    const device = resolveDevice(user, isAdmin(user), ctx.params.id)
    const body = bodyOf(ctx)
    const task = submitTask({
      device,
      cmd: body.command || body.cmd,
      origin: 'api',
      force: body.force === true,
      actor: `token:${user.id}`
    })
    if (body.wait === false) {
      sendJson(ctx.res, 202, { task })
      return
    }
    const done = await waitTask(task.id, Math.min(Number(body.timeout_seconds) || 0, 300) * 1000 || undefined)
    sendJson(ctx.res, 200, { task: done })
  })

  router.get('/v1/tasks', async (ctx) => {
    const user = requireUser(ctx.req)
    sendJson(ctx.res, 200, {
      tasks: listTasks({
        userId: user.id,
        isAdmin: isAdmin(user),
        deviceId: ctx.url.searchParams.get('deviceId') || undefined,
        limit: Number(ctx.url.searchParams.get('limit') || 50)
      })
    })
  })

  router.post('/v1/tasks/:id/cancel', async (ctx) => {
    const user = requireUser(ctx.req)
    sendJson(ctx.res, 200, { task: cancelTask(ctx.params.id, user, isAdmin(user)) })
  })

  router.post('/v1/tasks/:id/approve', async (ctx) => {
    const user = requireUser(ctx.req)
    sendJson(ctx.res, 200, { task: approveTask(ctx.params.id, user, isAdmin(user)) })
  })
}
