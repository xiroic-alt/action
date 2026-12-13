import http from 'node:http'
import fs from 'node:fs'
import path from 'node:path'
import crypto from 'node:crypto'
import { config, ensureAdminToken } from './config.js'
import { log } from './log.js'
import { Router, HttpError, sendJson, readBody } from './http.js'
import { db, audit } from './store.js'
import {
  createUser, login as loginUser, createSession, readSession, destroySession,
  createApiToken, listTokens, revokeToken, userForToken, publicUser, rateLimit, findUserByEmail
} from './auth.js'
import {
  bus, listDevices, getDevice, registerDevice, claimByCode, dropAccess,
  submitTask, cancelTask, listTasks, getTaskForUser, pollTasks, completeTask, heartbeat,
  verifyDeviceRequest, waitTask, setDeviceAuthorization, hasAccess
} from './agent.js'
import { registerMcpTools } from './mcp.js'

ensureAdminToken(log)

const router = new Router()
const startedAt = Date.now()

function clientIp(req) {
  if (process.env.PENAGENT_TRUST_PROXY === '1') {
    const forwarded = req.headers['x-forwarded-for']
    if (forwarded) return String(forwarded).split(',')[0].trim()
  }
  return req.socket.remoteAddress?.replace(/^::ffff:/, '') || ''
}

function parseCookies(header) {
  const out = {}
  if (!header) return out
  for (const part of String(header).split(';')) {
    const idx = part.indexOf('=')
    if (idx < 0) continue
    out[part.slice(0, idx).trim()] = decodeURIComponent(part.slice(idx + 1).trim())
  }
  return out
}

function bearer(req) {
  const header = req.headers.authorization || ''
  const m = /^Bearer\s+(.+)$/i.exec(header)
  return m ? m[1].trim() : ''
}

/** 会话 cookie 或 Bearer 令牌都能认；写操作额外要求自定义头，挡掉跨站表单提交。 */
function authenticate(req) {
  const token = bearer(req)
  if (token) {
    const user = userForToken(token)
    if (user) return { user, via: 'token' }
  }
  const cookies = parseCookies(req.headers.cookie)
  const session = readSession(cookies.pa_session)
  if (session) return { user: session.user, via: 'cookie' }
  return null
}

function requireUser(req, { write = false } = {}) {
  const auth = authenticate(req)
  if (!auth) throw new HttpError(401, '未登录')
  if (auth.via === 'cookie' && write && req.headers['x-requested-with'] !== 'penagent') {
    throw new HttpError(403, '缺少 X-Requested-With 头（CSRF 防护）')
  }
  return auth.user
}

const isAdmin = (user) => user && user.role === 'admin'

/** 同 bodyOf，保留旧名字方便调用点阅读 */
function readJsonSafe(ctx) { return bodyOf(ctx) }

/** 请求体只读一次（main 里已经读进 ctx.raw），解析失败按 400 处理。 */
function bodyOf(ctx) {
  if (!ctx.raw || ctx.raw.length === 0) return {}
  try {
    return JSON.parse(ctx.raw.toString('utf8'))
  } catch {
    throw new HttpError(400, 'JSON 解析失败')
  }
}

/**
 * 会话用 HttpOnly cookie 承载：页面脚本碰不到令牌，XSS 也偷不走。
 * 反向代理上必须跑 HTTPS，否则 Secure 会被浏览器丢弃（
 * 本地调试时把 PENAGENT_COOKIE_SECURE=0 关掉）。
 */
function sessionCookie(token, maxAgeSec) {
  const secure = process.env.PENAGENT_COOKIE_SECURE === '0'
    ? ''
    : (config.publicUrl.startsWith('https://') || process.env.PENAGENT_COOKIE_SECURE === '1' ? '; Secure' : '')
  return `pa_session=${encodeURIComponent(token)}; Path=/; HttpOnly; SameSite=Lax; Max-Age=${maxAgeSec}${secure}`
}

/* ------------------------------ 认证 ------------------------------ */

router.post('/api/auth/register', async (ctx) => {
  rateLimit(`register:${ctx.ip}`, 5, 10 * 60 * 1000)
  const body = bodyOf(ctx)
  const user = await createUser({
    email: body.email,
    password: body.password,
    name: body.name,
    inviteCode: body.inviteCode,
    ip: ctx.ip
  })
  const token = createSession(user.id, { ip: ctx.ip, ua: ctx.req.headers['user-agent'] })
  ctx.res.setHeader('set-cookie', sessionCookie(token, Math.round(config.sessionTtlMs / 1000)))
  sendJson(ctx.res, 201, {
    user: publicUser(user),
    notice: '注册成功，接下来在设备上取控制码，再在这里输入完成绑定'
  })
})

router.post('/api/auth/login', async (ctx) => {
  rateLimit(`login:${ctx.ip}`, 10, 5 * 60 * 1000)
  const body = bodyOf(ctx)
  const user = await loginUser({ email: body.email, password: body.password, ip: ctx.ip })
  const token = createSession(user.id, { ip: ctx.ip, ua: ctx.req.headers['user-agent'] })
  ctx.res.setHeader('set-cookie', sessionCookie(token, Math.round(config.sessionTtlMs / 1000)))
  sendJson(ctx.res, 200, { user: publicUser(user) })
})

router.post('/api/auth/logout', async (ctx) => {
  const cookies = parseCookies(ctx.req.headers.cookie)
  destroySession(cookies.pa_session)
  ctx.res.setHeader('set-cookie', 'pa_session=; Path=/; HttpOnly; SameSite=Lax; Max-Age=0')
  sendJson(ctx.res, 200, { ok: true })
})

router.get('/api/auth/me', async (ctx) => {
  const user = requireUser(ctx.req)
  sendJson(ctx.res, 200, { user: publicUser(user) })
})

router.get('/api/auth/config', async (ctx) => {
  sendJson(ctx.res, 200, {
    registration: { mode: config.registration.mode, requiresInvite: Boolean(config.registration.inviteCode) },
    limits: config.deviceHints,
    service: { name: 'PenAgent', version: '0.1.0', uptimeSec: Math.round((Date.now() - startedAt) / 1000) }
  })
})

/* ------------------------------ 设备与配对 ------------------------------ */

router.get('/api/devices', async (ctx) => {
  const user = requireUser(ctx.req)
  sendJson(ctx.res, 200, { devices: listDevices({ user, isAdmin: isAdmin(user) }) })
})

/* 输入控制码即接入设备：没有"绑定"，任何账号都能用同一个码控制 */
router.post('/api/access', async (ctx) => {
  const user = requireUser(ctx.req, { write: true })
  /* 6 位码可枚举：按账号限流 */
  rateLimit(`access:${user.id}`, 20, 10 * 60 * 1000)
  const body = await readJsonSafe(ctx)
  const device = claimByCode(body.code, user, ctx.ip)
  bus.emit('state', { reason: 'device.claim' })
  sendJson(ctx.res, 200, { ok: true, device })
})

/* 离开设备（只是不再是你的访问对象，设备本身继续对其它账号开放） */
router.delete('/api/devices/:id', async (ctx) => {
  const user = requireUser(ctx.req, { write: true })
  dropAccess(ctx.params.id, user, isAdmin(user))
  sendJson(ctx.res, 200, { ok: true })
})

router.post('/api/devices/:id/authorize', async (ctx) => {
  const user = requireUser(ctx.req, { write: true })
  const body = await readJsonSafe(ctx)
  sendJson(ctx.res, 200, setDeviceAuthorization(user, ctx.params.id, body.minutes, isAdmin(user)))
})

/* ------------------------------ 任务 ------------------------------ */

router.post('/api/tasks', async (ctx) => {
  const user = requireUser(ctx.req, { write: true })
  rateLimit(`task:${user.id}`, 120, 60 * 1000)
  const body = bodyOf(ctx)
  const device = getDevice(body.deviceId)
  if (!device) throw new HttpError(404, '设备不存在')
  if (!isAdmin(user) && !hasAccess(device, user.id)) throw new HttpError(403, '没有该设备的控制码访问权')
  if (!isAdmin(user) && !hasAccess(device, user.id)) throw new HttpError(403, '没有该设备的控制码访问权')
  const task = submitTask({
    device,
    cmd: body.cmd,
    origin: 'console',
    note: body.note,
    force: Boolean(body.force),
    actorId: user.id
  })
  sendJson(ctx.res, 201, { task })
})

/* 授权窗口：设备端由用户亲手设置，控制台可以查看/延长/立即收回 */
router.post('/api/devices/:id/authorize', async (ctx) => {
  const user = requireUser(ctx.req, { write: true })
  const body = bodyOf(ctx)
  const result = setDeviceAuthorization(user, ctx.params.id, body.minutes, isAdmin(user))
  sendJson(ctx.res, 200, result)
})

router.get('/api/tasks', async (ctx) => {
  const user = requireUser(ctx.req)
  sendJson(ctx.res, 200, {
    tasks: listTasks({
      user,
      isAdmin: isAdmin(user),
      deviceId: ctx.url.searchParams.get('deviceId') || undefined,
      limit: Number(ctx.url.searchParams.get('limit') || 50)
    })
  })
})

router.post('/api/tasks/:id/cancel', async (ctx) => {
  const user = requireUser(ctx.req, { write: true })
  sendJson(ctx.res, 200, { task: cancelTask(ctx.params.id, user, isAdmin(user)) })
})

/* ------------------------------ 令牌与审计 ------------------------------ */

router.get('/api/tokens', async (ctx) => {
  const user = requireUser(ctx.req)
  sendJson(ctx.res, 200, { tokens: listTokens(user.id) })
})

router.post('/api/tokens', async (ctx) => {
  const user = requireUser(ctx.req, { write: true })
  const body = bodyOf(ctx)
  const created = createApiToken(user.id, body.name)
  sendJson(ctx.res, 201, created)
})

router.delete('/api/tokens/:id', async (ctx) => {
  const user = requireUser(ctx.req, { write: true })
  revokeToken(user.id, ctx.params.id)
  sendJson(ctx.res, 200, { ok: true })
})

router.get('/api/audit', async (ctx) => {
  const user = requireUser(ctx.req)
  const limit = Math.min(Number(ctx.url.searchParams.get('limit') || 100), 500)
  const accessible = new Set(listDevices({ user, isAdmin: isAdmin(user) }).map((d) => d.id))
  const entries = audit.tail(400).filter((e) => {
    if (isAdmin(user)) return true
    if (e.userId === user.id || e.by === user.id || e.actorId === user.id) return true
    return Boolean(e.deviceId && accessible.has(e.deviceId))
  })
  sendJson(ctx.res, 200, { entries: entries.slice(-limit) })
})

/* ------------------------------ SSE ------------------------------ */

const sseClients = new Set()

router.get('/api/events', async (ctx) => {
  const user = requireUser(ctx.req)
  const { res } = ctx
  res.writeHead(200, {
    'content-type': 'text/event-stream; charset=utf-8',
    'cache-control': 'no-store, no-transform',
    connection: 'keep-alive',
    'x-accel-buffering': 'no'
  })
  res.write('retry: 3000\n\n')
  const client = { res, userId: user.id, admin: isAdmin(user) }
  sseClients.add(client)
  const ping = setInterval(() => {
    try { res.write(': ping\n\n') } catch { /* 连接已断，等 close 事件清理 */ }
  }, 25000)
  ping.unref?.()
  ctx.req.on('close', () => {
    clearInterval(ping)
    sseClients.delete(client)
  })
  ctx.handled = true
})

function broadcast(event, payload) {
  const frame = `event: ${event}\ndata: ${JSON.stringify(payload)}\n\n`
  const device = payload && payload.deviceId ? getDevice(payload.deviceId) : null
  for (const client of sseClients) {
    if (!client.admin && device && !hasAccess(device, client.userId)) continue
    try { client.res.write(frame) } catch { sseClients.delete(client) }
  }
}

bus.on('task', (task) => broadcast('task', task))
bus.on('state', (state) => {
  for (const client of sseClients) {
    try { client.res.write(`event: state\ndata: ${JSON.stringify(state)}\n\n`) } catch { sseClients.delete(client) }
  }
})

/* ------------------------------ 设备侧接口 ------------------------------ */

/**
 * 设备注册：一个 secret 换回固定的 deviceId/deviceKey/控制码。
 * 设备重装、重启、换网络都拿回同一个码——这就是"给出控制码就能控制"的前提。
 */
router.post('/api/device/register', async (ctx) => {
  rateLimit(`devreg:${ctx.ip}`, 60, 10 * 60 * 1000)
  const body = bodyOf(ctx)
  const result = registerDevice({ secret: body.secret, name: body.name, model: body.model, ip: ctx.ip })
  sendJson(ctx.res, 200, { ...result, limits: config.deviceHints, serverTime: Date.now() })
})

router.get('/api/device/poll', async (ctx) => {
  const { req } = ctx
  const check = verifyDeviceRequest(req, Buffer.alloc(0), ctx.url.pathname)
  if (!check.ok) throw new HttpError(401, check.error)
  const device = check.device
  heartbeat(device.id, ctx.ip)
  const tasks = await pollTasks(device.id)
  if (ctx.res.writableEnded) return
  sendJson(ctx.res, 200, { tasks, serverTime: Date.now() })
})

router.post('/api/device/result', async (ctx) => {
  const check = verifyDeviceRequest(ctx.req, ctx.raw, ctx.url.pathname)
  if (!check.ok) throw new HttpError(401, check.error)
  const body = JSON.parse(ctx.raw.length ? ctx.raw.toString('utf8') : '{}')
  const result = completeTask(body.taskId, body, check.device.id)
  sendJson(ctx.res, result.ok ? 200 : 400, result)
})

router.post('/api/device/heartbeat', async (ctx) => {
  const check = verifyDeviceRequest(ctx.req, ctx.raw, ctx.url.pathname)
  if (!check.ok) throw new HttpError(401, check.error)
  const body = ctx.raw.length ? JSON.parse(ctx.raw.toString('utf8')) : {}
  heartbeat(check.device.id, ctx.ip, body)
  sendJson(ctx.res, 200, { ok: true, serverTime: Date.now() })
})

/* ------------------------------ 健康检查 ------------------------------ */

router.get('/health', async (ctx) => {
  sendJson(ctx.res, 200, {
    ok: true,
    uptimeSec: Math.round((Date.now() - startedAt) / 1000),
    devices: Object.keys(db.data.devices).length,
    users: Object.keys(db.data.users).length,
    memoryMb: Math.round(process.memoryUsage().rss / 1048576)
  })
})

router.get('/v1/task/:id', async (ctx) => {
  const user = requireUser(ctx.req)
  const task = getTaskForUser(ctx.params.id, user.id, isAdmin(user))
  if (!task) throw new HttpError(404, '任务不存在')
  sendJson(ctx.res, 200, { task })
})

registerMcpTools(router, { requireUser, isAdmin, publicUser })

/* ------------------------------ 静态文件 ------------------------------ */

const MIME = {
  '.html': 'text/html; charset=utf-8',
  '.js': 'text/javascript; charset=utf-8',
  '.css': 'text/css; charset=utf-8',
  '.svg': 'image/svg+xml',
  '.png': 'image/png',
  '.ico': 'image/x-icon',
  '.json': 'application/json; charset=utf-8',
  '.webmanifest': 'application/manifest+json'
}

function serveStatic(req, res, pathname) {
  const rel = pathname === '/' ? '/index.html' : pathname
  const file = path.join(config.publicDir, path.normalize(rel).replace(/^(\.\.[/\\])+/, ''))
  if (!file.startsWith(config.publicDir)) return false
  let stat
  try {
    stat = fs.statSync(file)
  } catch {
    return false
  }
  if (!stat.isFile()) return false
  const etag = `W/"${stat.size}-${stat.mtimeMs}"`
  if (req.headers['if-none-match'] === etag) {
    res.writeHead(304, { etag })
    res.end()
    return true
  }
  res.writeHead(200, {
    'content-type': MIME[path.extname(file)] || 'application/octet-stream',
    'content-length': stat.size,
    etag,
    'cache-control': 'no-cache',
    /* 公开服务默认带上基本安全头；CSP 允许页面只用自身脚本 */
    'x-content-type-options': 'nosniff',
    'referrer-policy': 'same-origin',
    'content-security-policy': "default-src 'self'; img-src 'self' data:; style-src 'self' 'unsafe-inline'; script-src 'self'; connect-src 'self'"
  })
  fs.createReadStream(file).pipe(res)
  return true
}

/* ------------------------------ 组装 HTTP 服务 ------------------------------ */

const CORS_HEADERS = {
  'access-control-allow-origin': '*',
  'access-control-allow-headers': 'authorization, content-type, mcp-session-id',
  'access-control-allow-methods': 'GET, POST, DELETE, OPTIONS',
  'access-control-expose-headers': 'mcp-session-id'
}

const server = http.createServer(async (req, res) => {
  const url = new URL(req.url, `http://${req.headers.host || 'localhost'}`)
  const ip = clientIp(req)

  /* 给其他 AI 工具用的 /v1 与 /mcp 允许跨域；浏览器端只走同源，不加 CORS */
  const crossOrigin = url.pathname.startsWith('/v1/') || url.pathname === '/mcp'
  if (crossOrigin) {
    for (const [k, v] of Object.entries(CORS_HEADERS)) res.setHeader(k, v)
    if (req.method === 'OPTIONS') {
      res.writeHead(204)
      res.end()
      return
    }
  }

  if (req.method === 'GET' || req.method === 'HEAD') {
    if (!url.pathname.startsWith('/api/') && !url.pathname.startsWith('/v1/') && url.pathname !== '/mcp') {
      if (serveStatic(req, res, url.pathname)) return
    }
  }

  const matched = router.match(req.method, url.pathname)
  if (!matched) {
    if (!res.headersSent) sendJson(res, 404, { error: '接口不存在' })
    else res.end()
    return
  }
  if (matched.error) {
    sendJson(res, matched.error.status, { error: matched.error.message })
    return
  }

  const ctx = { req, res, url, ip, params: matched.params, raw: Buffer.alloc(0), handled: false }
  try {
    if (req.method === 'POST' || req.method === 'DELETE') {
      ctx.raw = await readBody(req)
    }
    await matched.handler(ctx)
    if (!res.writableEnded && !ctx.handled) sendJson(res, 200, { ok: true })
  } catch (err) {
    const status = err.status || 400
    if (status >= 500) log.error(`${req.method} ${url.pathname} 失败:`, err)
    else log.debug(`${req.method} ${url.pathname} -> ${status}: ${err.message}`)
    if (res.headersSent) {
      try { res.end() } catch { /* 已经断开 */ }
    } else {
      sendJson(res, status, { error: err.message || '请求失败' })
    }
  }
})

/* 长轮询会占住连接：把 keepAlive/头部超时调到能覆盖挂起时间 */
server.keepAliveTimeout = config.limits.pollHoldMs + 15000
server.headersTimeout = config.limits.pollHoldMs + 20000
server.requestTimeout = 0

server.listen(config.port, config.host, () => {
  log.info(`PenAgent 后端已启动 http://${config.host}:${config.port}`)
  log.info(`账号模式: ${config.registration.mode}${config.registration.inviteCode ? '（需要邀请码）' : ''}`)
  if (config.ai.apiKey) log.info(`AI 已配置: ${config.ai.model} @ ${config.ai.baseUrl}`)
})

function shutdown(signal) {
  log.info(`收到 ${signal}，正在关闭…`)
  for (const client of sseClients) {
    try { client.res.end() } catch { /* ignore */ }
  }
  server.close(() => {
    db.flush()
    process.exit(0)
  })
  setTimeout(() => process.exit(0), 4000).unref()
}

process.on('SIGTERM', () => shutdown('SIGTERM'))
process.on('SIGINT', () => shutdown('SIGINT'))
process.on('unhandledRejection', (err) => log.error('未处理的 Promise 拒绝:', err))
process.on('uncaughtException', (err) => {
  log.error('未捕获异常:', err)
  shutdown('uncaughtException')
})
