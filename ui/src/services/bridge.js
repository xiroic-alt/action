/*
 * 与 native 插件 libjsapi_penctl.so 的唯一接口层。
 *
 * 分工很关键：网络长轮询、shell 执行、签名都在 native 的 worker 线程里，
 * 这里只负责"叫它开始/停止"和"读状态快照"，JS 线程永远不会被阻塞几十秒。
 */

/* native 模块由固件按 ES 模块注册；打包时 aiot-cli 把它当外部模块，不会内联。
 * 注意导出的是【构造函数】（与 wifi-login 的 new Panet() 同理），方法在原型上。 */
import { Penctl as PenctlCtor } from 'penctl'

/* 服务器地址随包内置（native 侧也有同一份兜底），不需要也不应该让用户填 */
const DEFAULT_BASE = 'https://pen.xiro.qzz.io'

const Penctl = (function () {
  try {
    return typeof PenctlCtor === 'function' ? new PenctlCtor() : PenctlCtor
  } catch (e) {
    return null
  }
})()

export function nativeType() {
  return typeof PenctlCtor
}

/* 只读快照：最近执行过的命令（仅内存，退出即清） */
export const history = []

let Event = null
let loopToken = 0
let pollTimer = null
let lastCompleted = -1

const state = {
  /* 授权窗口是本机概念：JS 侧保留一份，native 只负责上报给服务器 */
  autoUntil: 0,
  autoMinutes: 0,
  bound: false
}

export function nativeReady() {
  return Boolean(Penctl && typeof Penctl.start === 'function')
}

export function nativeError() {
  return nativeReady() ? '' : 'penctl 模块未加载'
}

function parse(text, fallback) {
  if (!text) return fallback
  if (typeof text === 'object') return text
  try { return JSON.parse(text) } catch (e) { return fallback }
}

/**
 * 业务数据目录。x6pro(OS 4.3.5) 上 globalThis.$dataDir 是空的，
 * 所以再按固件的包布局推导一次：/userdisk/miniapp/data/mini_app/pkg/<appid>/data
 */
export function dataDirCandidates() {
  const list = []
  try { if (globalThis.$dataDir) list.push(String(globalThis.$dataDir).replace(/\/+$/, '')) } catch (e) {}
  let appid = ''
  try { appid = String(globalThis.$appid || '') } catch (e) {}
  if (appid) list.push('/userdisk/miniapp/data/mini_app/pkg/' + appid + '/data')
  list.push('/userdisk/miniapp/data/mini_app/data')
  return list.filter(function (v, i, a) { return v && a.indexOf(v) === i })
}

export function dataDir() {
  return dataDirCandidates()[0] || ''
}

/* ------------------------------ 授权窗口 ------------------------------ */

export function authRemainingSec() {
  return Math.max(0, Math.round((state.autoUntil - Date.now()) / 1000))
}

export function authMinutes() { return state.autoMinutes }

export function setAuthMinutes(minutes) {
  const n = Number(minutes) || 0
  state.autoMinutes = n > 0 ? n : 0
  state.autoUntil = n > 0 ? Date.now() + n * 60000 : 0
  if (nativeReady()) Penctl.setAutoUntil(state.autoUntil).catch(function () {})
  return state.autoUntil
}

export function clearAuth() {
  state.autoMinutes = 0
  state.autoUntil = 0
  if (nativeReady()) Penctl.setAutoUntil(0).catch(function () {})
}

export function syncAuth() {
  if (nativeReady()) Penctl.setAutoUntil(state.autoUntil).catch(function () {})
}

/* ------------------------------ 绑定 ------------------------------ */

export const DEFAULT_BASE_URL = DEFAULT_BASE

/** 启动流程：恢复本地凭据 → 没凭据就用内置地址注册一次 → 返回快照 */
/* 这台固件只把 console.error 写进 YD_PEN_APP.log，排障日志一律走它 */
function dbg(msg) {
  try { console.error('[penagent] ' + msg) } catch (e) {}
}

export async function init() {
  if (!nativeReady()) return { bound: false }
  const candidates = dataDirCandidates()
  dbg('dataDir candidates=' + JSON.stringify(candidates))
  let snapshot = { bound: false }
  for (let i = 0; i < candidates.length; i++) {
    try {
      snapshot = parse(await Penctl.restore(candidates[i]), { bound: false })
      dbg('restore ' + candidates[i] + ' -> bound=' + snapshot.bound)
      if (snapshot.bound) break
    } catch (e) { dbg('restore failed: ' + errText(e)) }
  }
  if (!snapshot.bound) {
    try {
      dbg('binding default baseUrl')
      await saveBinding({ baseUrl: DEFAULT_BASE })
      dbg('enroll start (background)')
      await enroll()
      snapshot = await waitEnrolled(25000)
      dbg('enroll done code=' + (snapshot && snapshot.code))
    } catch (e) {
      dbg('init failed: ' + errText(e))
      snapshot = { bound: false, error: errText(e) }
    }
  }
  return snapshot
}

export async function binding() {
  if (!nativeReady()) return { bound: false, baseUrl: '', deviceId: '', deviceName: '', error: nativeError() }
  return parse(await Penctl.binding(), { bound: false })
}

export async function saveBinding(opts) {
  if (!nativeReady()) throw new Error('原生插件未加载')
  const raw = await Penctl.bind(JSON.stringify({
    baseUrl: opts.baseUrl || '',
    name: opts.name || '',
    dataDir: dataDir()
  }))
  return parse(raw, {})
}

export async function unbind() {
  stopLoop()
  clearAuth()
  if (!nativeReady()) return
  try { await Penctl.unbind() } catch (e) { /* 已经解绑 */ }
}

/* ------------------------------ 注册 / 控制码 ------------------------------ */

/**
 * 设备注册：一个本地 secret 换回固定的 deviceId 与控制码。
 * 控制码就是授权凭据——任何人（任何账号）在网页输入它都能控制这台笔，
 * 所以这里没有"绑定/配对"这一步。
 */
export async function enroll() {
  if (!nativeReady()) throw new Error('原生插件未加载')
  return parse(await Penctl.enroll(JSON.stringify({ dataDir: dataDir(), baseUrl: DEFAULT_BASE })), { pending: true })
}

/** native 在后台线程注册，这里只轮询结果（不阻塞 JS 线程，避免被看门狗杀掉） */
export async function waitEnrolled(timeoutMs) {
  const deadline = Date.now() + (timeoutMs || 25000)
  while (Date.now() < deadline) {
    const snap = await binding()
    if (snap && snap.bound) return snap
    if (snap && snap.enrollError) throw new Error(snap.enrollError)
    await new Promise(function (r) { setTimeout(r, 400) })
  }
  throw new Error('登记超时：请检查网络后重试')
}

/* ------------------------------ 执行循环 ------------------------------ */

export async function status() {
  if (!nativeReady()) return { running: false, state: 'no-native' }
  return parse(await Penctl.status(), { running: false })
}

/**
 * 启动 worker 并开始读状态。
 * onEvent: {type:'start'|'done'|'error'|'state', ...}
 */
export async function startLoop(onEvent) {
  if (!nativeReady()) throw new Error('原生插件未加载')
  const token = ++loopToken
  syncAuth()
  await Penctl.start()
  if (pollTimer) clearInterval(pollTimer)
  pollTimer = setInterval(function () {
    if (token !== loopToken) return
    status().then(function (snap) {
      if (token !== loopToken) return
      state.bound = Boolean(snap.bound)
      trackHistory(snap)
      onEvent && onEvent({ type: 'state', snapshot: snap })
    }).catch(function (e) {
      onEvent && onEvent({ type: 'error', message: errText(e) })
    })
  }, 1200)
  return token
}

export function stopLoop() {
  loopToken += 1
  if (pollTimer) {
    clearInterval(pollTimer)
    pollTimer = null
  }
  if (nativeReady()) Penctl.stop().catch(function () {})
}

/* 切后台/退出时：先停 worker，再收回授权，避免窗口在后台继续有效 */
export function stopAll(opts) {
  stopLoop()
  if (opts && opts.revokeAuthorization && state.autoUntil > 0) {
    clearAuth()
    if (nativeReady()) {
      /* 停下前补一次心跳把 autoUntil=0 推给服务器 */
      Penctl.start().then(function () { return Penctl.stop() }).catch(function () {})
    }
  }
}

function trackHistory(snap) {
  if (typeof snap.completed !== 'number') return
  if (lastCompleted < 0) {
    lastCompleted = snap.completed
    return
  }
  if (snap.completed > lastCompleted && snap.lastCmd) {
    history.unshift({
      cmd: snap.lastCmd,
      code: snap.lastCode,
      stdout: snap.lastOutput || '',
      stderr: '',
      elapsedMs: 0,
      at: snap.lastCmdAt || Date.now()
    })
    if (history.length > 50) history.pop()
  }
  lastCompleted = snap.completed
}

function errText(e) {
  return (e && e.message) ? e.message : String(e)
}

/* app.js 不 import 本模块，通过这个全局对象拿到"切后台的收尾动作" */
globalThis.__penagent = { stopAll: stopAll, authRemainingSec: authRemainingSec, clearAuth: clearAuth }
