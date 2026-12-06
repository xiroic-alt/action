/*
 * 账号存储 (RK / panet 文件版, 原生库不可用时回退固件 KV)。
 * 逻辑全在 store-core.js, 本文件只提供"文件读写"这一层平台差异。
 *
 * 【UI 与后端分离】本文件不静态 import 'panet':
 *   静态 import 在模块链接期解析, 原生库缺失时会让所有页面共用的 chunk
 *   整体加载失败 => 整个应用黑屏。改为运行时动态加载 (platform/panet-native.js),
 *   加载不到就退回固件键值存储, 界面照常显示并给出提示。
 */
import { createStore } from './store-core.js'
import { getPanet } from './platform/panet-native.js'
import { kvGet, kvSet, kvRemove, ACCOUNT_KEY, subKey } from './platform/fw-store.js'

var _storePath = null
var _memText = ''

/* 取原生文件客户端; 不可用返回 null (调用方转用固件 KV) */
async function client() {
  var c = await getPanet()
  if (!c || typeof c.readFile !== 'function') return null
  return c
}

function dataDir() {
  try {
    return globalThis.$dataDir || ''
  } catch (e) {
    return ''
  }
}

function storePath() {
  if (_storePath !== null) return _storePath
  var dir = ''
  try {
    dir = globalThis.$dataDir || ''
  } catch (e) {
    dir = ''
  }
  _storePath = dir ? dir + '/wifi_account.json' : ''
  return _storePath
}

var api = createStore({
  read: async function () {
    var p = storePath()
    var c = await client()
    if (c && p) {
      try {
        return await c.readFile(p)
      } catch (e) {}
    }
    /* 原生文件不可用: 退回固件 KV (键名与 32 位平台版一致, 数据可跨平台续用) */
    var r = await kvGet(ACCOUNT_KEY)
    if (r.ok) return typeof r.value === 'string' ? r.value : JSON.stringify(r.value)
    return _memText
  },
  readKey: async function (name) {
    var d = dataDir()
    var c = await client()
    if (c && d) {
      try {
        return await c.readFile(d + '/' + name + '.json')
      } catch (e) {}
    }
    var r = await kvGet(subKey(name))
    if (!r.ok || r.value == null) return ''
    return typeof r.value === 'string' ? r.value : JSON.stringify(r.value)
  },
  writeKey: async function (name, text) {
    var d = dataDir()
    var c = await client()
    if (c && d) {
      try {
        await c.writeFile(d + '/' + name + '.json', text)
        return true
      } catch (e) {}
    }
    return await kvSet(subKey(name), text)
  },

  write: async function (text) {
    var p = storePath()
    var c = await client()
    if (c && p) {
      try {
        await c.writeFile(p, text)
        return true
      } catch (e) {}
    }
    /* 原生文件不可用: 写固件 KV; KV 也没有才退化为内存 (本次运行有效) */
    _memText = text
    return await kvSet(ACCOUNT_KEY, text)
  },
})

export async function loadAccount(ssid) {
  return api.loadAccount(ssid)
}

export async function saveAccount(acc, ssid) {
  return api.saveAccount(acc, ssid)
}

/* 已保存网络的账号摘要(不含密码), 供手动服务器场景挑选复用 */
export async function listAccountSummaries(currentSsid) {
  return api.listAccountSummaries(currentSsid)
}

export async function forgetPassword(ssid) {
  return api.forgetPassword(ssid)
}

export async function clearAccount(ssid) {
  return api.clearAccount(ssid)
}

/*
 * 删除 data 目录下的单个文件 (清理页用): wifi.log / wifi.log.legacy / status.json。
 * 不存在也算成功(幂等), panet.removeFile 对 ENOENT 不报错。
 */
export async function removeDataFile(name) {
  var d = dataDir()
  if (!d) return false
  var f = String(name || '').replace(/^\/+/, '')
  if (!f) return false
  var c = await client()
  if (c) {
    try {
      await c.removeFile(d + '/' + f)
      return true
    } catch (e) {}
  }
  return await kvRemove(subKey(f.replace(/\.json$/, '')))
}

/* 清除全部网络槽位的账号(设置里"空间清理"入口用) */
export async function clearAllAccounts() {
  return api.clearAllAccounts()
}

export async function readState() {
  return api.readState()
}

export async function writeState(patch) {
  return api.writeState(patch)
}

/*
 * 旧数据迁移: 早期版本把账号/日志/状态写在 /userdisk/xiro/ 下(规范外目录,
 * 既不参与设置"空间清理", 卸载也不清理)。业务数据现已统一到 <appid>/data/,
 * 这里把旧文件搬进来 —— 只在【目标不存在】且【源可读】时搬, 绝不覆盖新数据。
 * 返回 { moved: [名字...], skipped: [名字...] }。
 */
export async function migrateLegacy() {
  var moved = []
  var skipped = []
  var d = dataDir()
  if (!d) return { moved: moved, skipped: skipped }
  /* 原生文件不可用时无法迁移旧文件 —— 明确说明, 不误报也不误删 */
  var c = await client()
  if (!c) {
    return {
      moved: moved,
      skipped: skipped,
      reason: '原生文件模块不可用, 跳过旧文件迁移(账号走固件 KV, 键与结构未变)',
    }
  }
  /* 一次性标记用 data 目录下的标记文件, 不走 state 层 —— 迁移发生在启动早期,
   * 与兼容性检测的状态读并发, 共用 state 会互相干扰 */
  var mark = d + '/.legacy_migrated'
  try {
    var done = await c.readFile(mark)
    if (done) return { moved: moved, skipped: skipped, reason: '已迁移过' }
  } catch (e0) {}
  var pairs = [
    ['/userdisk/xiro/wifi_account.json', d + '/wifi_account.json', '账号'],
    ['/userdisk/xiro/status.json', d + '/status.json', '检测结果'],
    ['/userdisk/xiro/wifi.log', d + '/wifi.log.legacy', '旧日志']
  ]
  for (var i = 0; i < pairs.length; i++) {
    var src = pairs[i][0]
    var dst = pairs[i][1]
    var label = pairs[i][2]
    try {
      var content = await c.readFile(src)
      if (!content) continue
      var exists = ''
      try { exists = await c.readFile(dst) } catch (e1) { exists = '' }
      if (exists) { skipped.push(label) }
      else {
        await c.writeFile(dst, content)
        moved.push(label)
      }
      try { await c.removeFile(src) } catch (e3) {}
    } catch (e2) {}
  }
  try { await c.writeFile(mark, '1') } catch (e4) {}
  return { moved: moved, skipped: skipped }
}

