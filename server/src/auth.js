import crypto from 'node:crypto'
import { config } from './config.js'
import { db, audit } from './store.js'
import { log } from './log.js'

/* ---------- 口令哈希 ---------- */
/* 用 scrypt（Node 内置，无额外依赖）。参数按 OWASP 建议：N=2^15, r=8, p=1。 */

const SCRYPT = { N: 1 << 15, r: 8, p: 1, keylen: 32 }

function scrypt(password, salt, params) {
  return new Promise((resolve, reject) => {
    crypto.scrypt(password, salt, params.keylen, { N: params.N, r: params.r, p: params.p, maxmem: 128 * params.N * params.r * 2 }, (err, key) => {
      if (err) reject(err)
      else resolve(key)
    })
  })
}

export async function hashPassword(password) {
  const salt = crypto.randomBytes(16)
  const key = await scrypt(String(password), salt, SCRYPT)
  return `scrypt$${SCRYPT.N}$${SCRYPT.r}$${SCRYPT.p}$${salt.toString('base64')}$${key.toString('base64')}`
}

export async function verifyPassword(password, stored) {
  try {
    const [scheme, N, r, p, saltB64, keyB64] = String(stored).split('$')
    if (scheme !== 'scrypt') return false
    const salt = Buffer.from(saltB64, 'base64')
    const expected = Buffer.from(keyB64, 'base64')
    const actual = await scrypt(String(password), salt, { N: Number(N), r: Number(r), p: Number(p), keylen: expected.length })
    return expected.length === actual.length && crypto.timingSafeEqual(expected, actual)
  } catch {
    return false
  }
}

const sha256 = (text) => crypto.createHash('sha256').update(String(text)).digest('hex')

/* ---------- 用户 ---------- */

const EMAIL_RE = /^[^\s@]+@[^\s@]+\.[^\s@]{2,}$/

export function normalizeEmail(email) {
  return String(email || '').trim().toLowerCase()
}

export function findUserByEmail(email) {
  const target = normalizeEmail(email)
  return Object.values(db.data.users).find((u) => u.email === target) || null
}

export function findUserById(id) {
  return db.data.users[id] || null
}

export function publicUser(user) {
  if (!user) return null
  return {
    id: user.id,
    email: user.email,
    role: user.role,
    createdAt: user.createdAt,
    lastLoginAt: user.lastLoginAt || null,
    name: user.name || ''
  }
}

export async function createUser({ email, password, name = '', role = 'user', ip = '', inviteCode = '' }) {
  const mail = normalizeEmail(email)
  if (!EMAIL_RE.test(mail)) throw new Error('邮箱格式不正确')
  if (String(password).length < 8) throw new Error('口令至少 8 位')
  if (findUserByEmail(mail)) throw new Error('该邮箱已注册')
  if (Object.keys(db.data.users).length >= config.registration.maxUsers) throw new Error('注册名额已满')
  if (config.registration.mode === 'closed') throw new Error('本服务当前未开放注册')
  if (config.registration.inviteCode && String(inviteCode) !== config.registration.inviteCode) {
    throw new Error('邀请码不正确')
  }
  const user = {
    id: `u_${crypto.randomBytes(8).toString('hex')}`,
    email: mail,
    name: String(name || '').slice(0, 40),
    role,
    hash: await hashPassword(password),
    createdAt: Date.now(),
    lastLoginAt: null,
    loginFails: 0,
    lockedUntil: 0
  }
  db.data.users[user.id] = user
  db.touch()
  audit.write({ type: 'user.register', userId: user.id, email: mail, ip })
  log.info(`新用户 ${mail} (${user.id})`)
  return user
}

/** 登录：失败计数 + 锁定，避免公开服务被撞库。 */
export async function login({ email, password, ip = '' }) {
  const user = findUserByEmail(email)
  const now = Date.now()
  /* 用户不存在也要跑一次哈希，避免用响应时间区分"账号是否存在" */
  if (!user) {
    await hashPassword(String(password || ''))
    throw new Error('邮箱或口令错误')
  }
  if (user.lockedUntil > now) throw new Error('登录失败次数过多，请稍后再试')
  const ok = await verifyPassword(password, user.hash)
  if (!ok) {
    user.loginFails = (user.loginFails || 0) + 1
    if (user.loginFails >= config.registration.maxLoginFails) {
      user.lockedUntil = now + config.registration.lockMs
      user.loginFails = 0
      audit.write({ type: 'user.locked', userId: user.id, ip })
    }
    db.touch()
    throw new Error('邮箱或口令错误')
  }
  user.loginFails = 0
  user.lockedUntil = 0
  user.lastLoginAt = now
  db.touch()
  audit.write({ type: 'user.login', userId: user.id, ip })
  return user
}

/* ---------- 会话 ---------- */

export function createSession(userId, { ip = '', ua = '' } = {}) {
  const token = crypto.randomBytes(32).toString('base64url')
  const key = sha256(token)
  db.data.sessions[key] = {
    userId,
    createdAt: Date.now(),
    expiresAt: Date.now() + config.sessionTtlMs,
    ip,
    ua: String(ua || '').slice(0, 120)
  }
  db.touch()
  return token
}

export function readSession(token) {
  if (!token) return null
  const key = sha256(token)
  const session = db.data.sessions[key]
  if (!session) return null
  if (session.expiresAt < Date.now()) {
    delete db.data.sessions[key]
    db.touch()
    return null
  }
  const user = findUserById(session.userId)
  if (!user) {
    delete db.data.sessions[key]
    db.touch()
    return null
  }
  return { session, user }
}

export function destroySession(token) {
  if (!token) return
  delete db.data.sessions[sha256(token)]
  db.touch()
}

export function pruneSessions() {
  const now = Date.now()
  let changed = false
  for (const [key, session] of Object.entries(db.data.sessions)) {
    if (session.expiresAt < now) {
      delete db.data.sessions[key]
      changed = true
    }
  }
  if (changed) db.touch()
}

/* ---------- API 令牌（给其他 AI 工具 / MCP 客户端用） ---------- */

export function createApiToken(userId, name) {
  const count = Object.values(db.data.tokens).filter((t) => t.userId === userId && !t.revokedAt).length
  if (count >= config.registration.maxTokensPerUser) throw new Error('令牌数量已达上限')
  const secret = `pa_${crypto.randomBytes(24).toString('hex')}`
  const record = {
    id: `tk_${crypto.randomBytes(6).toString('hex')}`,
    userId,
    name: String(name || 'default').slice(0, 40),
    prefix: secret.slice(0, 10),
    hash: sha256(secret),
    createdAt: Date.now(),
    lastUsedAt: null,
    revokedAt: null
  }
  db.data.tokens[record.id] = record
  db.touch()
  audit.write({ type: 'token.create', userId, tokenId: record.id, name: record.name })
  /* 明文只在这里出现一次 */
  return { token: secret, info: publicToken(record) }
}

export function publicToken(record) {
  return {
    id: record.id,
    name: record.name,
    prefix: record.prefix,
    createdAt: record.createdAt,
    lastUsedAt: record.lastUsedAt,
    revoked: Boolean(record.revokedAt)
  }
}

export function listTokens(userId) {
  return Object.values(db.data.tokens)
    .filter((t) => t.userId === userId && !t.revokedAt)
    .map(publicToken)
}

export function revokeToken(userId, id) {
  const record = db.data.tokens[id]
  if (!record || record.userId !== userId) throw new Error('令牌不存在')
  record.revokedAt = Date.now()
  db.touch()
  audit.write({ type: 'token.revoke', userId, tokenId: id })
}

export function userForToken(secret) {
  if (!secret || !secret.startsWith('pa_')) return null
  const hash = sha256(secret)
  for (const record of Object.values(db.data.tokens)) {
    if (record.revokedAt || record.hash !== hash) continue
    record.lastUsedAt = Date.now()
    db.touch()
    return findUserById(record.userId)
  }
  return null
}

/* ---------- 简易限流 ---------- */
/* 单进程内存计数足够；多副本部署时应换成 Redis 或按 IP 在反代层限流。 */

const buckets = new Map()

export function rateLimit(key, limit, windowMs) {
  const now = Date.now()
  let bucket = buckets.get(key)
  if (!bucket || bucket.resetAt < now) {
    bucket = { count: 0, resetAt: now + windowMs }
    buckets.set(key, bucket)
  }
  bucket.count += 1
  if (buckets.size > 20000) {
    for (const [k, b] of buckets) if (b.resetAt < now) buckets.delete(k)
  }
  if (bucket.count > limit) {
    const retryAfter = Math.ceil((bucket.resetAt - now) / 1000)
    const err = new Error('请求过于频繁')
    err.status = 429
    err.retryAfter = retryAfter
    throw err
  }
}

setInterval(pruneSessions, 60 * 1000).unref()
