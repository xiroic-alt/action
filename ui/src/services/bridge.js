/*
 * 与 native 插件 libjsapi_penctl.so 的唯一接口层。
 *
 * 分工很关键：网络长轮询、shell 执行、签名都在 native 的 worker 线程里，
 * 这里只负责"叫它开始/停止"和"读状态快照"，JS 线程永远不会被阻塞几十秒。
 */

/* native 模块由固件按 ES 模块注册；打包时 aiot-cli 把它当外部模块，不会内联 */
import { Penctl } from 'penctl'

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

function dataDir() {
  try { return globalThis.$dataDir || '' } catch (e) { return '' }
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

export async function init() {
  if (!nativeReady()) return { bound: false }
  const raw = await Penctl.restore(dataDir())
  return parse(raw, { bound: false })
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

/* ------------------------------ 配对 ------------------------------ */

export async function requestPairCode() {
  if (!nativeReady()) throw new Error('原生插件未加载')
  return parse(await Penctl.pairStart(), {})
}

export async function pairState() {
  if (!nativeReady()) throw new Error('原生插件未加载')
  return parse(await Penctl.pairPoll(), { status: 'unknown' })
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
