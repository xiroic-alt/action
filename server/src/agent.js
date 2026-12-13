import crypto from 'node:crypto'
import { EventEmitter } from 'node:events'
import { config } from './config.js'
import { db, audit } from './store.js'
import { log } from './log.js'
import { classifyCommand } from './policy.js'

const MAX_TASKS = 600
const TASK_KEEP_MS = 6 * 3600 * 1000
/* 单次授权窗口上限 24 小时：再长就等于长期后门 */
const MAX_AUTO_MS = 24 * 3600 * 1000

export const bus = new EventEmitter()
bus.setMaxListeners(200)

const now = () => Date.now()
const hex = (n) => crypto.randomBytes(n).toString('hex')
const sixDigits = () => String(crypto.randomInt(0, 1000000)).padStart(6, '0')
const sha256 = (t) => crypto.createHash('sha256').update(t).digest('hex')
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
    actorId: t.actorId,
    createdAt: t.createdAt,
    startedAt: t.startedAt,
    finishedAt: t.finishedAt,
    viaWindow: t.viaWindow,
    result: t.result
  }
}

export function listTasks({ user, isAdmin = false, deviceId, limit = 50 } = {}) {
  return [...tasks.values()]
    .filter((t) => {
      if (deviceId && t.deviceId !== deviceId) return false
      if (isAdmin) return true
      const device = db.data.devices[t.deviceId]
      return Boolean(device && hasAccess(device, user.id))
    })
    .sort((a, b) => b.createdAt - a.createdAt)
    .slice(0, Math.min(limit, 200))
    .map(publicTask)
}

export function getTaskForUser(id, user, isAdmin = false) {
  const task = tasks.get(id)
  if (!task) return null
  if (isAdmin) return publicTask(task)
  const device = db.data.devices[task.deviceId]
  if (!device || !hasAccess(device, user.id)) return null
  return publicTask(task)
}

/* ================= 设备与访问码 ================= */

/** 谁能控制这台设备：任何把控制码输进来过的账号（另外创建者永久可访问）。 */
export function hasAccess(device, userId) {
  if (!device || !userId) return false
  if (device.createdBy === userId) return true
  return Array.isArray(device.access) && device.access.some((a) => a.userId === userId)
}

function uniqueCode() {
  const used = new Set(Object.values(db.data.devices).map((d) => d.code))
  let code = sixDigits()
  for (let i = 0; i < 200 && used.has(code); i += 1) code = sixDigits()
  return code
}

/**
 * 设备注册：设备只需要一个 secret（第一次生成后存在本地 flash）。
 * 同一个 secret 永远换回同一个 deviceId / 同一个控制码，重启、重装都不会变。
 */
export function registerDevice({ secret, name, model, ip }) {
  if (!secret || String(secret).length < 16) throw new Error('secret 太短')
  const secretHash = sha256(String(secret))
  let device = Object.values(db.data.devices).find((d) => d.secretHash === secretHash)
  if (device) {
    if (!device.code) device.code = uniqueCode()
    if (!device.key) device.key = hex(24)
    if (name && device.name !== name) device.name = String(name).slice(0, 40)
    device.lastSeenAt = now()
    db.touch()
    return { deviceId: device.id, deviceKey: device.key, code: device.code, name: device.name }
  }
  device = {
    id: `pen_${hex(6)}`,
    secretHash,
    key: hex(24),
    code: uniqueCode(),
    name: String(name || '词典笔').slice(0, 40),
    model: String(model || '').slice(0, 60),
    createdBy: null,
    access: [],
    createdAt: now(),
    lastSeenAt: now(),
    autoUntil: 0,
    version: ''
  }
  db.data.devices[device.id] = device
  db.touch()
  audit.write({ type: 'device.register', deviceId: device.id, code: device.code, ip })
  log.info(`设备注册 ${device.id} 控制码 ${device.code}`)
  bus.emit('state', { reason: 'device.added' })
  return { deviceId: device.id, deviceKey: device.key, code: device.code, name: device.name }
}

/** 输入控制码即获得控制权；同一个控制码可以被任意多个账号使用。 */
export function claimByCode(code, user, ip = '') {
  const target = String(code || '').trim()
  if (!/^\d{6}$/.test(target)) throw new Error('控制码是 6 位数字')
  const device = Object.values(db.data.devices).find((d) => d.code === target)
  if (!device) throw new Error('控制码不存在')
  if (!device.access) device.access = []
  if (!device.createdBy) device.createdBy = user.id
  if (!device.access.some((a) => a.userId === user.id)) {
    device.access.push({ userId: user.id, addedAt: now(), ip })
    audit.write({ type: 'device.claim', deviceId: device.id, userId: user.id, ip })
 log.info(`账号 ${user.id} 通过控制码接入设备 ${device.id}`)
  }
  db.touch()
  bus.emit('state', { reason: 'device.claim' })
  return deviceSummary(device)
}

export function dropAccess(deviceId, user, isAdmin = false) {
  const device = db.data.devices[deviceId]
  if (!device) throw new Error('设备不存在')
  if (isAdmin) {
    delete db.data.devices[deviceId]
    audit.write({ type: 'device.remove', deviceId, by: user.id })
  } else {
    device.access = (device.access || []).filter((a) => a.userId !== user.id)
    audit.write({ type: 'device.leave', deviceId, userId: user.id })
    if (device.createdBy === user.id) device.createdBy = null
  }
  db.touch()
  bus.emit('state', { reason: 'device.updated' })
}

function deviceSummary(d) {
  return {
    id: d.id,
    name: d.name,
    model: d.model,
    code: d.code,
    version: d.version || '',
    online: now() - (d.lastSeenAt || 0) < 45000,
    lastSeenAt: d.lastSeenAt || 0,
    ip: d.ip || '',
    autoUntil: d.autoUntil || 0,
    autoRemainingSec: Math.max(0, Math.round(((d.autoUntil || 0) - now()) / 1000)),
    accessCount: (d.access || []).length
  }
}

export function listDevices({ user, isAdmin = false } = {}) {
  return Object.values(db.data.devices)
    .filter((d) => isAdmin || hasAccess(d, user.id))
    .map(deviceSummary)
    .sort((a, b) => b.lastSeenAt - a.lastSeenAt)
}

export function getDevice(id) {
  return db.data.devices[id] || null
}

/** 控制台可代设备开关授权窗口（例如用户不在笔旁边，或要紧急收回）。 */
export function setDeviceAuthorization(user, deviceId, minutes, isAdmin = false) {
  const device = db.data.devices[deviceId]
  if (!device) throw new Error('设备不存在')
  if (!isAdmin && !hasAccess(device, user.id)) throw new Error('无权操作该设备')
  const clamped = Math.max(0, Math.min(Number(minutes) || 0, MAX_AUTO_MS / 60000))
  device.autoUntil = clamped ? now() + clamped * 60000 : 0
  device.autoGrantedAt = clamped ? now() : 0
  db.touch()
  audit.write({ type: 'device.authorize', deviceId, minutes: clamped, autoUntil: device.autoUntil, source: 'console', by: user.id })
  bus.emit('state', { reason: 'device.authorize' })
  return { deviceId, autoUntil: device.autoUntil, autoRemainingSec: Math.max(0, Math.round((device.autoUntil - now()) / 1000)) }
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

export function submitTask({ device, cmd, origin = 'console', note = '', force = false, actorId = '' }) {
  if (!device) throw new Error('设备不存在')
  const text = String(cmd || '').trim()
  if (!text) throw new Error('命令为空')
  if (text.length > 4000) throw new Error('命令过长')

  const risk = classifyCommand(text)
  const windowActive = Boolean(device.autoUntil && device.autoUntil > now())
  if (!windowActive && !force) {
    const err = new Error('设备当前不在授权时间内：请在词典笔上设置授权时长（或由控制台开启授权）后再下发命令')
    err.status = 409
    err.code = 'not_authorized'
    throw err
  }
  const task = {
    id: `t_${hex(6)}`,
    deviceId: device.id,
    cmd: text,
    origin,
    note: String(note || '').slice(0, 200),
    actorId,
    level: risk.level,
    risk: risk.reason,
    state: 'queued',
    viaWindow: windowActive,
    approvedAt: now(),
    approver: windowActive ? 'device-window' : actorId,
    createdAt: now(),
    startedAt: null,
    finishedAt: null,
    result: null
  }
  tasks.set(task.id, task)
  pruneTasks()
  audit.write({ type: 'task.create', taskId: task.id, deviceId: device.id, cmd: text, level: risk.level, origin, actorId })
  bus.emit('task', publicTask(task))
  wakePoll(device.id)
  return publicTask(task)
}

export function cancelTask(id, user, isAdmin = false) {
  const task = tasks.get(id)
  if (!task) throw new Error('任务不存在')
  const device = db.data.devices[task.deviceId]
  if (!isAdmin && !(device && hasAccess(device, user.id))) throw new Error('无权操作该任务')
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
    out.push({ id: task.id, cmd: task.cmd, timeoutMs: config.limits.cmdTimeoutMs, maxOutputBytes: config.limits.maxOutputBytes })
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

/** 设备心跳：上报授权窗口（由用户在笔上亲手设置，服务器只做上限钳制）。 */
export function heartbeat(deviceId, ip, info = {}) {
  const device = db.data.devices[deviceId]
  if (!device) return false
  device.lastSeenAt = now()
  if (ip) device.ip = ip
  if (info.version) device.version = String(info.version).slice(0, 40)
  if (info.model) device.model = String(info.model).slice(0, 60)
  if (info.autoUntil !== undefined) {
    const value = Math.min(Number(info.autoUntil) || 0, now() + MAX_AUTO_MS)
    if (Math.abs(value - (device.autoUntil || 0)) > 5000) {
      audit.write({ type: 'device.authorize', deviceId, autoUntil: value, minutes: Math.round(value / 60000), source: 'device' })
    }
    device.autoUntil = value
    device.autoGrantedAt = value ? now() : 0
  }
  db.touch()
  return true
}

setInterval(() => {
  const deadline = config.limits.cmdTimeoutMs * 2
  for (const task of tasks.values()) {
    if (task.state !== 'running') continue
    if (now() - (task.sentAt || task.startedAt || task.createdAt) < deadline) continue
    task.state = 'failed'
    task.finishedAt = now()
    task.result = { code: 124, stdout: '', stderr: '设备未在超时时间内回报结果', truncated: false, elapsedMs: deadline }
    audit.write({ type: 'task.timeout', taskId: task.id, deviceId: task.deviceId })
    bus.emit('task', publicTask(task))
    const waiter = taskWaiters.get(task.id)
    if (waiter) {
      taskWaiters.delete(task.id)
      waiter(publicTask(task))
    }
  }
}, 15000).unref()
