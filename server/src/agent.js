import crypto from 'node:crypto'
import { EventEmitter } from 'node:events'
import { config } from './config.js'
import { db, audit } from './store.js'
import { log } from './log.js'
import { classifyCommand, needsApproval } from './policy.js'

const MAX_TASKS = 600
/* 单次授权窗口上限 24 小时：再长就等于长期后门了 */
const MAX_AUTO_MS = 24 * 3600 * 1000
const TASK_KEEP_MS = 6 * 3600 * 1000

/** 服务器内部事件总线：SSE 推送与审计都挂在这里，避免各处理函数互相引用。 */
export const bus = new EventEmitter()
bus.setMaxListeners(200)

const now = () => Date.now()
const hex = (n) => crypto.randomBytes(n).toString('hex')
const sixDigits = () => String(crypto.randomInt(0, 1000000)).padStart(6, '0')
const sha256 = (text) => crypto.createHash('sha256').update(text).digest('hex')
const hmac = (key, text) => crypto.createHmac('sha256', key).update(text).digest('hex')

export function safeEqual(a, b) {
  const ba = Buffer.from(String(a))
  const bb = Buffer.from(String(b))
  if (ba.length !== bb.length) return false
  return crypto.timingSafeEqual(ba, bb)
}

/* ================= 任务 ================= */

const tasks = new Map()
const taskWaiters = new Map()
const pollWaiters = new Map()

function pruneTasks() {
  const cutoff = now() - TASK_KEEP_MS
  for (const [id, t] of tasks) {
    if (t.createdAt < cutoff && ['done', 'failed', 'canceled'].includes(t.state)) tasks.delete(id)
  }
  while (tasks.size > MAX_TASKS) {
    const oldest = [...tasks.values()].sort((a, b) => a.createdAt - b.createdAt)[0]
    if (!oldest) break
    tasks.delete(oldest.id)
  }
}

export function publicTask(t) {
  return {
    id: t.id,
    deviceId: t.deviceId,
    cmd: t.cmd,
    origin: t.origin,
    level: t.level,
    risk: t.risk,
    state: t.state,
    note: t.note,
    createdAt: t.createdAt,
    startedAt: t.startedAt,
    finishedAt: t.finishedAt,
    result: t.result
  }
}

export function listTasks({ userId, isAdmin = false, deviceId, limit = 50 } = {}) {
  return [...tasks.values()]
    .filter((t) => (isAdmin || t.ownerId === userId) && (!deviceId || t.deviceId === deviceId))
    .sort((a, b) => b.createdAt - a.createdAt)
    .slice(0, Math.min(limit, 200))
    .map(publicTask)
}

export function getTaskForUser(id, userId, isAdmin = false) {
  const task = tasks.get(id)
  if (!task) return null
  if (!isAdmin && task.ownerId !== userId) return null
  return publicTask(task)
}

/* ================= 设备与控制码 ================= */

export function listDevices({ userId, isAdmin = false } = {}) {
  return Object.values(db.data.devices)
    .filter((d) => isAdmin || d.ownerId === userId)
    .map((d) => ({
      id: d.id,
      name: d.name,
      model: d.model,
      version: d.version || '',
      ownerId: d.ownerId,
      createdAt: d.createdAt,
      lastSeenAt: d.lastSeenAt || 0,
      ip: d.ip || '',
      online: now() - (d.lastSeenAt || 0) < 45000,
      /* 授权窗口：窗口内设备不再逐条弹确认，AI 可以直接执行任意命令 */
      autoUntil: d.autoUntil || 0,
      autoRemainingSec: Math.max(0, Math.round(((d.autoUntil || 0) - now()) / 1000))
    }))
    .sort((a, b) => b.lastSeenAt - a.lastSeenAt)
}

export function getDevice(id) {
  return db.data.devices[id] || null
}

export function removeDevice(userId, id, isAdmin = false) {
  const device = db.data.devices[id]
  if (!device || (!isAdmin && device.ownerId !== userId)) throw new Error('设备不存在')
  delete db.data.devices[id]
  db.touch()
  audit.write({ type: 'device.remove', deviceId: id, by: userId })
  bus.emit('state', { reason: 'device.removed' })
}

function countDevices(ownerId) {
  return Object.values(db.data.devices).filter((d) => d.ownerId === ownerId).length
}

/**
 * 设备申请控制码。设备侧没有账号，只能"亮出一个码等人认领"；
 * 认领时把设备绑定到认领它的账号名下，之后只有该账号（或管理员）能给它下命令。
 */
export function createPair({ name, model, secret, ip }) {
  if (!secret || String(secret).length < 16) throw new Error('secret 太短')
  /* 同一台设备重复申请时复用未过期的码，避免刷出大量 pending */
  const secretHash = sha256(secret)
  for (const p of Object.values(db.data.pairs)) {
    if (p.secretHash === secretHash && p.status === 'pending' && now() < p.expiresAt) {
      return { pendingId: p.pendingId, code: p.code, expiresAt: p.expiresAt }
    }
  }
  const pendingId = hex(12)
  const used = new Set(Object.values(db.data.pairs).map((p) => p.code))
  let code = sixDigits()
  for (let i = 0; i < 100 && used.has(code); i += 1) code = sixDigits()
  const entry = {
    pendingId,
    code,
    secretHash,
    name: String(name || '词典笔').slice(0, 40),
    model: String(model || '').slice(0, 60),
    ip: ip || '',
    status: 'pending',
    ownerId: null,
    createdAt: now(),
    expiresAt: now() + config.pairCodeTtlMs
  }
  db.data.pairs[pendingId] = entry
  /* 过期 pending 顺手清掉，防止无限增长 */
  for (const [id, p] of Object.entries(db.data.pairs)) {
    if (p.status !== 'pending' && now() > p.expiresAt + 3600 * 1000) delete db.data.pairs[id]
  }
  db.touch()
  audit.write({ type: 'pair.create', pendingId, code, name: entry.name, ip: entry.ip })
  bus.emit('state', { reason: 'pair.create' })
  return { pendingId, code, expiresAt: entry.expiresAt }
}

function findPairByCode(code) {
  const target = String(code || '').trim()
  return Object.values(db.data.pairs).find((p) => p.code === target) || null
}

export function listPairsForUser(userId, isAdmin = false) {
  const out = []
  for (const [pendingId, p] of Object.entries(db.data.pairs)) {
    if (now() > p.expiresAt + 3600 * 1000) {
      delete db.data.pairs[pendingId]
      continue
    }
    if (!isAdmin && p.ownerId && p.ownerId !== userId) continue
    out.push({ pendingId, code: p.code, name: p.name, model: p.model, status: p.status, expiresAt: p.expiresAt })
  }
  db.touch()
  return out
}

/** 账号认领控制码：设备在确认前不认识任何账号，控制码就是他唯一的凭据。 */
export function approvePair(code, user) {
  const pair = findPairByCode(code)
  if (!pair) throw new Error('控制码不存在或已过期')
  if (pair.status === 'claimed') throw new Error('该控制码已被使用')
  if (now() > pair.expiresAt) throw new Error('控制码已过期，请在设备上重新获取')
  if (countDevices(user.id) >= config.registration.maxDevicesPerUser) throw new Error('该账号绑定的设备数已达上限')
  pair.status = 'approved'
  pair.ownerId = user.id
  pair.approvedAt = now()
  db.touch()
  audit.write({ type: 'pair.approve', code: pair.code, ownerId: user.id, name: pair.name })
  bus.emit('state', { reason: 'pair.approve' })
  return { pendingId: pair.pendingId, name: pair.name, model: pair.model }
}

/** 设备轮询申请状态：approved 后一次性发放 deviceId + key（明文只在这次响应里）。 */
export function pairStatus(pendingId, secret) {
  const pair = db.data.pairs[pendingId]
  if (!pair) return { status: 'unknown' }
  if (!safeEqual(pair.secretHash, sha256(String(secret || '')))) return { status: 'forbidden' }
  if (pair.status !== 'approved') {
    return { status: now() > pair.expiresAt ? 'expired' : pair.status, code: pair.code, expiresAt: pair.expiresAt }
  }
  if (pair.deviceId) return { status: 'claimed', deviceId: pair.deviceId }

  const device = {
    id: `pen_${hex(6)}`,
    ownerId: pair.ownerId,
    name: pair.name,
    model: pair.model,
    key: hex(24),
    createdAt: now(),
    lastSeenAt: 0,
    ip: pair.ip
  }
  db.data.devices[device.id] = device
  pair.status = 'claimed'
  pair.deviceId = device.id
  db.touch()
  audit.write({ type: 'pair.claim', deviceId: device.id, ownerId: pair.ownerId, name: device.name })
  log.info(`设备 ${device.id} 已绑定账号 ${pair.ownerId}`)
  bus.emit('state', { reason: 'device.added' })
  return {
    status: 'claimed',
    deviceId: device.id,
    deviceKey: device.key,
    name: device.name,
    limits: config.deviceHints
  }
}

/* ================= 设备请求签名 ================= */

const seenNonces = new Map()

function rememberNonce(deviceId, nonce) {
  const cutoff = now() - 5 * 60 * 1000
  if (seenNonces.size > 8000) {
    for (const [k, v] of seenNonces) if (v < cutoff) seenNonces.delete(k)
  }
  const key = `${deviceId}:${nonce}`
  if (seenNonces.has(key)) return false
  seenNonces.set(key, now())
  return true
}

/**
 * 设备侧每个请求都签名，密钥只存在设备本地 flash 与服务器 state.json（0600）：
 *   x-pen-device / x-pen-ts / x-pen-nonce / x-pen-sig
 *   sig = HMAC-SHA256(key, ts \n nonce \n METHOD \n path \n sha256(body))
 * 时间窗 5 分钟 + nonce 去重，挡重放。
 */
export function verifyDeviceRequest(req, bodyBuffer, pathname) {
  const deviceId = req.headers['x-pen-device']
  const ts = Number(req.headers['x-pen-ts'])
  const nonce = req.headers['x-pen-nonce']
  const sig = req.headers['x-pen-sig']
  if (!deviceId || !ts || !nonce || !sig) return { ok: false, error: '缺少签名头' }
  const device = db.data.devices[deviceId]
  if (!device) return { ok: false, error: '设备未登记' }
  if (Math.abs(now() - ts) > 5 * 60 * 1000) return { ok: false, error: '时间戳超出窗口' }
  const bodyHash = sha256(bodyBuffer || Buffer.alloc(0))
  const expect = hmac(device.key, `${ts}\n${nonce}\n${req.method}\n${pathname}\n${bodyHash}`)
  if (!safeEqual(expect, sig)) return { ok: false, error: '签名不匹配' }
  if (!rememberNonce(deviceId, nonce)) return { ok: false, error: '重放请求' }
  return { ok: true, device }
}

/* ================= 派发 ================= */

/**
 * 下发命令。产品定位是"授权窗口内无需逐条确认"：
 *   · 设备在授权时间内 ⇒ 立刻执行（没有任何弹窗/审批环节）；
 *   · 设备不在授权时间内 ⇒ 直接拒绝（409），而不是挂起等人工——
 *     AI 调用方拿到明确错误就知道要让用户去笔上开授权，不会一直傻等。
 * force 只留给控制台/接口的人工兜底（显式承担风险）。
 */
export function submitTask({ device, cmd, origin = 'console', note = '', force = false, actor = 'console' }) {
  if (!device) throw new Error('设备不存在')
  const text = String(cmd || '').trim()
  if (!text) throw new Error('命令为空')
  if (text.length > 4000) throw new Error('命令过长')

  const risk = classifyCommand(text)
  const task = {
    id: `t_${hex(6)}`,
    ownerId: device.ownerId,
    deviceId: device.id,
    cmd: text,
    origin,
    note: String(note || '').slice(0, 200),
    level: risk.level,
    risk: risk.reason,
    state: 'queued',
    createdAt: now(),
    startedAt: null,
    finishedAt: null,
    result: null
  }
  const windowActive = Boolean(device.autoUntil && device.autoUntil > now())
  if (!windowActive && !force) {
    const err = new Error('设备当前不在授权时间内：请在词典笔上设置授权时长（或由控制台开启授权）后再下发命令')
    err.status = 409
    err.code = 'not_authorized'
    err.reason = `device ${device.id} autoUntil=${device.autoUntil || 0}`
    throw err
  }
  task.viaWindow = windowActive
  task.approvedAt = now()
  task.approver = windowActive ? 'device-window' : actor
  tasks.set(task.id, task)
  pruneTasks()
  audit.write({ type: 'task.create', taskId: task.id, deviceId: device.id, ownerId: device.ownerId, cmd: text, level: risk.level, state: task.state, origin })
  bus.emit('task', publicTask(task))
  if (task.state === 'queued') wakePoll(device.id)
  return publicTask(task)
}

export function approveTask(id, user, isAdmin = false) {
  const task = tasks.get(id)
  if (!task) throw new Error('任务不存在')
  if (!isAdmin && task.ownerId !== user.id) throw new Error('无权操作该任务')
  if (task.state !== 'pending') throw new Error(`任务状态为 ${task.state}，不能批准`)
  task.state = 'queued'
  task.approvedAt = now()
  task.approver = user.id
  audit.write({ type: 'task.approve', taskId: id, by: user.id, cmd: task.cmd, level: task.level })
  bus.emit('task', publicTask(task))
  wakePoll(task.deviceId)
  return publicTask(task)
}

export function cancelTask(id, user, isAdmin = false) {
  const task = tasks.get(id)
  if (!task) throw new Error('任务不存在')
  if (!isAdmin && task.ownerId !== user.id) throw new Error('无权操作该任务')
  if (['done', 'failed', 'canceled'].includes(task.state)) throw new Error('任务已结束')
  task.state = 'canceled'
  task.finishedAt = now()
  audit.write({ type: 'task.cancel', taskId: id, by: user.id })
  bus.emit('task', publicTask(task))
  const waiter = taskWaiters.get(id)
  if (waiter) {
    taskWaiters.delete(id)
    waiter(publicTask(task))
  }
  return publicTask(task)
}

/* ================= 设备长轮询 ================= */

function wakePoll(deviceId) {
  const waiter = pollWaiters.get(deviceId)
  if (!waiter) return
  pollWaiters.delete(deviceId)
  clearTimeout(waiter.timer)
  waiter.resolve(takeQueued(deviceId))
}

function takeQueued(deviceId) {
  const out = []
  for (const task of tasks.values()) {
    if (task.deviceId !== deviceId || task.state !== 'queued') continue
    task.state = 'running'
    task.startedAt = now()
    task.sentAt = now()
    bus.emit('task', publicTask(task))
    out.push({
      id: task.id,
      cmd: task.cmd,
      timeoutMs: config.limits.cmdTimeoutMs,
      maxOutputBytes: config.limits.maxOutputBytes
    })
    if (out.length >= 4) break
  }
  return out
}

export function pollTasks(deviceId, holdMs = config.limits.pollHoldMs) {
  const ready = takeQueued(deviceId)
  if (ready.length) return Promise.resolve(ready)
  return new Promise((resolve) => {
    const waiter = { resolve }
    waiter.timer = setTimeout(() => {
      pollWaiters.delete(deviceId)
      resolve([])
    }, holdMs)
    pollWaiters.set(deviceId, waiter)
  })
}

export function completeTask(id, result, deviceId) {
  const task = tasks.get(id)
  if (!task) return { ok: false, error: '任务不存在' }
  if (task.deviceId !== deviceId) return { ok: false, error: '任务不属于该设备' }
  if (['done', 'failed', 'canceled'].includes(task.state)) return { ok: true, duplicated: true }

  const cap = config.limits.maxOutputBytes
  const stdout = String(result.stdout || '')
  const stderr = String(result.stderr || '')
  task.state = result.code === 0 ? 'done' : 'failed'
  task.finishedAt = now()
  task.result = {
    code: Number(result.code ?? -1),
    stdout: stdout.length > cap ? `${stdout.slice(0, cap)}\n...[输出被截断]` : stdout,
    stderr: stderr.length > cap ? `${stderr.slice(0, cap)}\n...[输出被截断]` : stderr,
    truncated: stdout.length > cap || stderr.length > cap,
    elapsedMs: Number(result.elapsedMs || 0)
  }
  audit.write({
    type: 'task.result',
    taskId: task.id,
    deviceId,
    ownerId: task.ownerId,
    code: task.result.code,
    elapsedMs: task.result.elapsedMs,
    stdoutHead: task.result.stdout.slice(0, 300)
  })
  bus.emit('task', publicTask(task))
  const waiter = taskWaiters.get(id)
  if (waiter) {
    taskWaiters.delete(id)
    waiter(publicTask(task))
  }
  return { ok: true }
}

/** AI/接口同步等待：最多等到 设备超时 + 5s，避免调用方无限挂住。 */
export function waitTask(id, timeoutMs = config.limits.cmdTimeoutMs + 5000) {
  const task = tasks.get(id)
  if (!task) return Promise.resolve(null)
  if (['done', 'failed', 'canceled'].includes(task.state)) return Promise.resolve(publicTask(task))
  return new Promise((resolve) => {
    const timer = setTimeout(() => {
      taskWaiters.delete(id)
      const current = tasks.get(id)
      resolve(current ? { ...publicTask(current), waiting: true } : null)
    }, timeoutMs)
    taskWaiters.set(id, (payload) => {
      clearTimeout(timer)
      resolve(payload)
    })
    timer.unref?.()
  })
}

/** 设备心跳同时上报自己的授权窗口（由设备界面上用户亲手设置，服务器只做上限钳制）。 */
export function heartbeat(deviceId, ip, info = {}) {
  const device = db.data.devices[deviceId]
  if (!device) return false
  device.lastSeenAt = now()
  if (ip) device.ip = ip
  if (info.version) device.version = String(info.version).slice(0, 40)
  if (info.autoUntil !== undefined) {
    const max = now() + MAX_AUTO_MS
    const value = Math.min(Number(info.autoUntil) || 0, max)
    if (Math.abs(value - (device.autoUntil || 0)) > 5000) {
      audit.write({
        type: 'device.authorize',
        deviceId,
        ownerId: device.ownerId,
        autoUntil: value,
        minutes: Math.round(value / 60000),
        source: 'device'
      })
    }
    device.autoUntil = value
    device.autoGrantedAt = value ? now() : 0
  }
  db.touch()
  return true
}

/** 控制台也能代设备开/关授权窗口（例如用户不在笔旁边，或要紧急收回）。 */
export function setDeviceAuthorization(user, deviceId, minutes, isAdmin = false) {
  const device = db.data.devices[deviceId]
  if (!device) throw new Error('设备不存在')
  if (!isAdmin && device.ownerId !== user.id) throw new Error('无权操作该设备')
  const clamped = Math.max(0, Math.min(Number(minutes) || 0, MAX_AUTO_MS / 60000))
  device.autoUntil = clamped ? now() + clamped * 60000 : 0
  device.autoGrantedAt = clamped ? now() : 0
  db.touch()
  audit.write({ type: 'device.authorize', deviceId, ownerId: device.ownerId, minutes: clamped, autoUntil: device.autoUntil, source: 'console', by: user.id })
  bus.emit('state', { reason: 'device.authorize' })
  return { deviceId, autoUntil: device.autoUntil, autoRemainingSec: Math.max(0, Math.round((device.autoUntil - now()) / 1000)) }
}

/* 设备发出去 2 倍超时没回结果 ⇒ 失败，保证 AI 不会永等 */
setInterval(() => {
  const deadline = config.limits.cmdTimeoutMs * 2
  for (const task of tasks.values()) {
    if (task.state !== 'running') continue
    if (now() - (task.sentAt || task.startedAt || task.createdAt) < deadline) continue
    task.state = 'failed'
    task.finishedAt = now()
    task.result = { code: 124, stdout: '', stderr: '设备未在超时时间内回报结果', truncated: false, elapsedMs: deadline }
    audit.write({ type: 'task.timeout', taskId: task.id, deviceId: task.deviceId, ownerId: task.ownerId })
    bus.emit('task', publicTask(task))
    const waiter = taskWaiters.get(task.id)
    if (waiter) {
      taskWaiters.delete(task.id)
      waiter(publicTask(task))
    }
  }
}, 15000).unref()
