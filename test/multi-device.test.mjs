/*
 * 离线测试: 多机型适配 (机型矩阵配置 + 运行期机型识别)。
 *
 * 依据 bs_haasui 开发文档《多机型适配》:
 *   - 位宽看固件用户态, 不看 SoC;
 *   - 同为 32 位 glibc 时 buildroot 与 Linaro 两档不可混用;
 *   - uClibc 只有 RV1106 用, 编出的 .so 不能给 glibc 机器用;
 *   - 运行期识别解析优先级 product -> board -> 原始值, 认不出时显示原始值, 【不猜】。
 *
 * 运行: node test/multi-device.test.mjs
 */

import assert from 'node:assert/strict'
import fs from 'node:fs'
import path from 'node:path'
import { fileURLToPath } from 'node:url'

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..')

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

/* ---- 机型矩阵配置 ---- */

const cfg = JSON.parse(fs.readFileSync(path.join(root, '.github/devices/cfg.json'), 'utf8'))
const seriesCfg = JSON.parse(fs.readFileSync(path.join(root, '.github/devices/series.json'), 'utf8'))

await test('cfg.json 的每个平台都声明了档位与机型', () => {
  for (const [key, v] of Object.entries(cfg)) {
    assert.ok(v.name, key + ' 缺少 name')
    assert.ok(v.artifact, key + ' 缺少 artifact')
    assert.ok(v.tier, key + ' 缺少 tier (文档按「架构 x libc」分档)')
    assert.ok(v.devices, key + ' 缺少 devices (机型清单)')
    if (v.native) {
      assert.ok(v.toolchain_url, key + ' 原生平台必须有 toolchain_url')
      assert.ok(v.toolchain_dir, key + ' 原生平台必须有 toolchain_dir')
      assert.ok(v.toolchain_gxx, key + ' 原生平台必须有 toolchain_gxx')
      assert.ok(v.abi_glibc, key + ' 原生平台必须有 abi_glibc')
      assert.ok(v.abi_glibcxx, key + ' 原生平台必须有 abi_glibcxx')
    }
  }
})

await test('工具链 URL 全部来自公开可访问的 Cloudpan 发布', () => {
  for (const [key, v] of Object.entries(cfg)) {
    if (!v.native) continue
    assert.match(
      v.toolchain_url,
      /^https:\/\/github\.com\/penosext\/Cloudpan\/releases\/download\/toolchains\//,
      key + ' 工具链应来自公开的 Cloudpan 发布, 实际: ' + v.toolchain_url
    )
  }
})

await test('32 位 glibc 的 buildroot 与 Linaro 是两个独立平台 (文档: 两档不能混)', () => {
  const glibc32 = Object.entries(cfg).filter(
    ([, v]) => v.native && v.tier.indexOf('32位 glibc') === 0
  )
  assert.ok(glibc32.length >= 2, '32 位 glibc 应至少有两个档位, 实际: ' + glibc32.length)
  const dirs = glibc32.map(([, v]) => v.toolchain_dir)
  assert.equal(new Set(dirs).size, dirs.length, '两档不能共用同一个工具链: ' + dirs.join(' / '))
})

await test('uClibc 平台的 ABI_GLIBC 为 none, 且与 glibc 平台工具链不同', () => {
  const uclibc = Object.entries(cfg).filter(([, v]) => v.native && v.tier === 'uClibc')
  assert.ok(uclibc.length >= 1, '缺少 uClibc 档')
  for (const [key, v] of uclibc) {
    assert.equal(v.abi_glibc, 'none', key + ' uClibc 目标没有 GLIBC 符号版本')
  }
  const glibcDirs = Object.entries(cfg)
    .filter(([, v]) => v.native && v.tier !== 'uClibc')
    .map(([, v]) => v.toolchain_dir)
  for (const [key, v] of uclibc) {
    assert.ok(!glibcDirs.includes(v.toolchain_dir), key + ' 不应与 glibc 平台共用工具链')
  }
})

await test('series.json 的每个系列都能在 cfg.json 找到对应平台', () => {
  for (const item of seriesCfg.series) {
    assert.ok(item.name, '系列缺少 name')
    assert.ok(cfg[item.platform], '系列 ' + item.name + ' 的平台 ' + item.platform + ' 不在 cfg.json 里')
    assert.ok(item.tier, '系列 ' + item.name + ' 缺少 tier')
    assert.ok(item.devices, '系列 ' + item.name + ' 缺少 devices')
  }
})

await test('一个平台最多对应一个系列 (避免同包重复发布)', () => {
  const seen = new Map()
  for (const item of seriesCfg.series) {
    assert.ok(!seen.has(item.platform), '平台 ' + item.platform + ' 被多个系列使用: ' +
      seen.get(item.platform) + ' / ' + item.name)
    seen.set(item.platform, item.name)
  }
})

await test('产物文件名互不重复 (同一轮构建几个机型不能同名)', () => {
  const arts = Object.entries(cfg).map(([, v]) => v.artifact)
  assert.equal(new Set(arts).size, arts.length, 'artifact 重名: ' + arts.join(' / '))
})

/* ---- 运行期机型识别 ---- */

const IDENT_URL = new URL('../ui/src/services/device-identity.js', import.meta.url).href

async function runIdent(script) {
  const { spawnSync } = await import('node:child_process')
  const r = spawnSync(process.execPath, ['--input-type=module', '-e', script], {
    encoding: 'utf8',
    timeout: 30000,
  })
  return { status: r.status, stdout: r.stdout || '', stderr: r.stderr || '' }
}

await test('有 product code 时按 product 取机型', async () => {
  const r = await runIdent(`
    globalThis.$falcon = { env: { custom: { deviceIdentity: { productCode: 'YDPX7-1', sku: 'X7' } } } }
    const { deviceIdentity } = await import('${IDENT_URL}')
    const d = deviceIdentity()
    if (d.model !== 'YDPX7-1') { console.error('model=' + d.model); process.exit(1) }
    if (d.source !== 'product') { console.error('source=' + d.source); process.exit(1) }
    console.log('ok')
  `)
  assert.equal(r.status, 0, r.stderr)
  assert.match(r.stdout, /ok/)
})

await test('没有 product 时回退 board', async () => {
  const r = await runIdent(`
    globalThis.$falcon = { env: { custom: { deviceIdentity: { boardModel: 'Rockchip RK3562 MELON LP4 V10 Board' } } } }
    const { deviceIdentity } = await import('${IDENT_URL}')
    const d = deviceIdentity()
    if (d.model !== 'Rockchip RK3562 MELON LP4 V10 Board') { console.error('model=' + d.model); process.exit(1) }
    if (d.source !== 'board') { console.error('source=' + d.source); process.exit(1) }
    console.log('ok')
  `)
  assert.equal(r.status, 0, r.stderr)
  assert.match(r.stdout, /ok/)
})

await test('只有 compatible 时取 SoC, 标记为原始值(不猜)', async () => {
  const r = await runIdent(`
    globalThis.$falcon = { env: { custom: { deviceIdentity: { dtCompatible: 'rockchip,rk3562-orange-v10' } } } }
    const { deviceIdentity } = await import('${IDENT_URL}')
    const d = deviceIdentity()
    if (d.soc !== 'RK3562') { console.error('soc=' + d.soc); process.exit(1) }
    if (d.source !== 'raw') { console.error('source=' + d.source); process.exit(1) }
    console.log('ok')
  `)
  assert.equal(r.status, 0, r.stderr)
  assert.match(r.stdout, /ok/)
})

await test('什么都认不出时 model 为空(不猜机型名)', async () => {
  const r = await runIdent(`
    globalThis.$falcon = { env: { custom: {} } }
    const { deviceIdentity } = await import('${IDENT_URL}')
    const d = deviceIdentity()
    if (d.model !== '') { console.error('model=' + d.model); process.exit(1) }
    console.log('ok')
  `)
  assert.equal(r.status, 0, r.stderr)
  assert.match(r.stdout, /ok/)
})

/* ---- 汇总 ---- */

console.log('')
console.log('multi-device: ' + passed + ' passed, ' + failed + ' failed')
if (failed) {
  for (const f of failures) {
    console.log('--- ' + f.name)
    console.log(f.error && f.error.stack ? f.error.stack : String(f.error))
  }
  process.exit(1)
}
