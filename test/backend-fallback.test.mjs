/*
 * 离线测试: 后端不可用时的降级行为 (UI 与后端分离)。
 *
 * 背景: 自研原生库 panet 之前是静态 import, 原生库缺失时会让所有页面共用的
 * chunk 在模块链接期整体失败 => 整个应用黑屏。改造后改为运行时动态加载,
 * 加载不到就退回固件通道。本套件锁定这个行为:
 *   - 后端不可用时 net 层【不抛异常】, 而是走固件通道;
 *   - 两条通道都没有时, 错误信息要能说清原因, 而不是 undefined;
 *   - 固件返回的各种形态 (result 字符串 / 对象 / error+resCode) 都要归一化正确。
 *
 * 运行: node test/backend-fallback.test.mjs
 */

import assert from 'node:assert/strict'
import { toRaw, parseResCode, asHeaderLines } from '../ui/src/services/platform/fw-http.js'

let passed = 0
let failed = 0
const failures = []

async function test(name, fn) {
  try {
    await fn()
    passed++
    console.log('  ok  ' + name)
  } catch (e) {
    failed++
    failures.push({ name, error: e })
    console.log('  FAIL ' + name + ': ' + (e && e.message ? e.message : e))
  }
}

/* ---- 固件 http 的形态归一化 ---- */

await test('固件返回响应体字符串 -> 200 + 原文', () => {
  const raw = toRaw({ result: '<html>portal</html>' })
  assert.equal(raw.statusCode, 200)
  assert.equal(raw.body, '<html>portal</html>')
})

await test('固件 204 空响应 -> 合成状态码 204 (不能当成 200+空体)', () => {
  const raw = toRaw({
    error: 3,
    result: { errorMessage: 'curl curl_easy_getinfo failed, res: 0, resCode:204' },
  })
  assert.equal(raw.statusCode, 204)
  assert.equal(raw.body.length, 0)
})

await test('固件 302 门户跳转 -> 合成状态码 302', () => {
  const raw = toRaw({ error: 3, result: { errorMessage: '... resCode:302' } })
  assert.equal(raw.statusCode, 302)
})

await test('固件真失败 (无 resCode) -> 抛错并带原始信息', () => {
  assert.throws(() => toRaw({ error: 3, result: { errorMessage: 'dns fail' } }), /dns fail/)
})

await test('固件返回对象形态 -> 取 statusCode/body', () => {
  const raw = toRaw({ result: { statusCode: 401, body: 'denied' } })
  assert.equal(raw.statusCode, 401)
  assert.equal(raw.body, 'denied')
})

await test('固件返回 null -> 抛错', () => {
  assert.throws(() => toRaw(null), /无返回/)
})

await test('resCode 解析: 无值返回 0', () => {
  assert.equal(parseResCode('nothing here'), 0)
  assert.equal(parseResCode('resCode:404'), 404)
  assert.equal(parseResCode('resCode = 500'), 500)
})

await test('请求头: 对象 -> 数组 "Name:value"', () => {
  const lines = asHeaderLines({ Referer: 'http://x/', Accept: 'text/html' })
  assert.deepEqual(lines, ['Referer:http://x/', 'Accept:text/html'])
})

await test('请求头: 已是数组时原样透传', () => {
  assert.deepEqual(asHeaderLines(['A:1']), ['A:1'])
})

await test('请求头: 过滤换行 (防头注入)', () => {
  const lines = asHeaderLines({ X: 'a\r\nInjected: 1' })
  assert.equal(lines.length, 1)
  /* 换行必须被消除: 否则固件会把 "Injected: 1" 当成一条独立请求头 */
  assert.ok(!/[\r\n]/.test(lines[0]), '值里仍有换行: ' + JSON.stringify(lines[0]))
})

/* ---- 动态加载层: 后端不可用时不得抛异常 ---- */

/*
 * panet-native.js 依赖 $falcon / globalThis, 这里用一个隔离的子进程跑,
 * 保证"原生模块缺失"这一场景被真实走到(而不是被测试框架的模块缓存掩盖)。
 */
await test('原生库缺失时 getPanet() 返回 null 而不是抛异常', async () => {
  const { spawnSync } = await import('node:child_process')
  const script = `
    import { getPanet, backendState } from '${new URL('../ui/src/services/platform/panet-native.js', import.meta.url).href}'
    const c = await getPanet()
    const st = backendState()
    // 关键: 没有原生库时不能抛, 必须给出 null + 一个非 ready 的状态
    if (c !== null) { console.error('expected null client'); process.exit(1) }
    if (st.nativeReady) { console.error('expected not ready'); process.exit(1) }
    if (!st.state) { console.error('expected state'); process.exit(1) }
    console.log('ok')
  `
  const r = spawnSync(process.execPath, ['--input-type=module', '-e', script], {
    encoding: 'utf8',
    timeout: 30000,
  })
  assert.equal(r.status, 0, '子进程失败: ' + (r.stderr || r.stdout))
  assert.match(r.stdout, /ok/)
})

await test('全局注入 Panet 时可直接就绪 (无需动态 import)', async () => {
  const { spawnSync } = await import('node:child_process')
  const script = `
    globalThis.Panet = function () {
      this.request = async () => ({ statusCode: 200, headers: [], body: 'aGk=' })
    }
    const { getPanet, backendState } = await import('${new URL('../ui/src/services/platform/panet-native.js', import.meta.url).href}')
    const c = await getPanet()
    if (!c) { console.error('expected client'); process.exit(1) }
    if (!backendState().nativeReady) { console.error('expected ready'); process.exit(1) }
    console.log('ok')
  `
  const r = spawnSync(process.execPath, ['--input-type=module', '-e', script], {
    encoding: 'utf8',
    timeout: 30000,
  })
  assert.equal(r.status, 0, '子进程失败: ' + (r.stderr || r.stdout))
  assert.match(r.stdout, /ok/)
})

/* ---- 汇总 ---- */

console.log('')
console.log('backend-fallback: ' + passed + ' passed, ' + failed + ' failed')
if (failed) {
  for (const f of failures) {
    console.log('--- ' + f.name)
    console.log(f.error && f.error.stack ? f.error.stack : String(f.error))
  }
  process.exit(1)
}
