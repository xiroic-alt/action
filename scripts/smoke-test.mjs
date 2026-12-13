#!/usr/bin/env node
/**
 * 端到端冒烟测试：不依赖词典笔，用脚本冒充设备。
 * 覆盖：注册 → 设备申请控制码 → 账号认领 → 设备拿到密钥 → 下发命令 →
 *       设备长轮询取到命令 → 回报结果 → 账号侧看到结果 → API 令牌 → MCP tools/call。
 *
 *   BASE=http://127.0.0.1:8730 INVITE=xxx node scripts/smoke-test.mjs
 */
import crypto from 'node:crypto'

const BASE = process.env.BASE || 'http://127.0.0.1:8730'
const INVITE = process.env.INVITE || ''
let cookie = ''
let failures = 0

function ok(name, condition, detail = '') {
  if (condition) {
    console.log(`  ✓ ${name}`)
  } else {
    failures += 1
    console.log(`  ✗ ${name}${detail ? ` — ${detail}` : ''}`)
  }
}

async function call(path, { method = 'GET', body, headers = {}, signed, deviceKey, deviceId } = {}) {
  const url = new URL(path, BASE)
  const payload = body ? JSON.stringify(body) : ''
  const finalHeaders = { ...headers }
  if (payload) finalHeaders['content-type'] = 'application/json'
  if (cookie) finalHeaders.cookie = cookie
  if (signed) {
    const ts = Date.now()
    const nonce = crypto.randomBytes(8).toString('hex')
    const bodyHash = crypto.createHash('sha256').update(payload).digest('hex')
    const sig = crypto
      .createHmac('sha256', deviceKey)
      .update(`${ts}\n${nonce}\n${method}\n${url.pathname}\n${bodyHash}`)
      .digest('hex')
    Object.assign(finalHeaders, {
      'x-pen-device': deviceId,
      'x-pen-ts': String(ts),
      'x-pen-nonce': nonce,
      'x-pen-sig': sig
    })
  }
  const res = await fetch(url, { method, headers: finalHeaders, body: payload || undefined })
  const setCookie = res.headers.getSetCookie?.() || []
  for (const c of setCookie) cookie = c.split(';')[0]
  const textBody = await res.text()
  let data = null
  try { data = textBody ? JSON.parse(textBody) : null } catch { data = { raw: textBody } }
  return { status: res.status, data }
}

const rnd = crypto.randomBytes(4).toString('hex')
const email = `smoke_${rnd}@example.com`
const password = 'smoke-test-pass-123'

console.log(`\n== PenAgent 冒烟测试 → ${BASE}`)

console.log('\n[1] 注册与登录')
const reg = await call('/api/auth/register', { method: 'POST', body: { email, password, inviteCode: INVITE } })
ok('注册成功', reg.status === 201, `status=${reg.status} ${JSON.stringify(reg.data)}`)
const me = await call('/api/auth/me')
ok('会话可用', me.status === 200 && me.data?.user?.email === email)

console.log('\n[2] 设备注册（拿到固定控制码）')
const deviceSecret = crypto.randomBytes(16).toString('hex')
const enrolled = await call('/api/device/register', {
  method: 'POST',
  body: { secret: deviceSecret, name: '冒烟测试笔', model: 'X6 Pro' }
})
ok('注册拿到设备与控制码', enrolled.status === 200 && /^\d{6}$/.test(enrolled.data?.code || ''), JSON.stringify(enrolled.data))
const deviceId = enrolled.data.deviceId
const deviceKey = enrolled.data.deviceKey
const code = enrolled.data.code

console.log('\n[3] 用控制码接入（无需绑定/审批）')
const claimed = await call('/api/access', { method: 'POST', body: { code }, headers: { 'x-requested-with': 'penagent' } })
ok('输入控制码即接入', claimed.status === 200 && claimed.data?.device?.id === deviceId, JSON.stringify(claimed.data))

const again = await call('/api/device/register', { method: 'POST', body: { secret: deviceSecret, name: '冒烟测试笔' } })
ok('同一 secret 换回同一控制码', again.data?.code === code && again.data?.deviceId === deviceId)

console.log('\n[4] 控制码不可枚举：错误码被拒')
const bad = await call('/api/access', { method: 'POST', body: { code: '000000' }, headers: { 'x-requested-with': 'penagent' } })
ok('错误控制码被拒绝', bad.status >= 400)

console.log('\n[5] 未授权时拒绝，授权后免确认执行')
const blocked = await call('/api/tasks', {
  method: 'POST',
  body: { deviceId, cmd: 'echo should-be-blocked' },
  headers: { 'x-requested-with': 'penagent' }
})
ok('未授权时直接拒绝(409)', blocked.status === 409, `status=${blocked.status}`)

/* 设备侧上报授权窗口（笔上用户亲手设置） */
const hb = await call('/api/device/heartbeat', {
  method: 'POST',
  signed: true,
  deviceKey,
  deviceId,
  body: { autoUntil: Date.now() + 10 * 60 * 1000, version: 'smoke' }
})
ok('设备心跳上报授权时间', hb.status === 200 && hb.data?.ok, JSON.stringify(hb.data))

const created = await call('/api/tasks', {
  method: 'POST',
  body: { deviceId, cmd: 'echo hello-penagent && whoami' },
  headers: { 'x-requested-with': 'penagent' }
})
ok('授权窗口内直接排队执行', created.status === 201 && created.data?.task?.state === 'queued', JSON.stringify(created.data?.task))
ok('任务标记来自设备授权', created.data?.task?.viaWindow === true)

const poll = await call('/api/device/poll', { signed: true, deviceKey, deviceId })
ok('设备取到命令', poll.status === 200 && poll.data?.tasks?.length === 1, JSON.stringify(poll.data))
const task = poll.data.tasks[0]

const reported = await call('/api/device/result', {
  method: 'POST',
  signed: true,
  deviceKey,
  deviceId,
  body: { taskId: task.id, code: 0, stdout: 'hello-penagent\nroot\n', stderr: '', elapsedMs: 12 }
})
ok('结果上报成功', reported.status === 200 && reported.data?.ok)

const tasks = await call('/api/tasks')
const done = tasks.data.tasks.find((t) => t.id === task.id)
ok('账号侧看到结果', done?.state === 'done' && done?.result?.stdout?.includes('hello-penagent'))

console.log('\n[6] 签名保护')
const forged = await call('/api/device/poll', { signed: true, deviceKey: 'x'.repeat(48), deviceId })
ok('错误密钥被拒绝', forged.status === 401, `status=${forged.status}`)

const revoked = await call('/api/device/heartbeat', { method: 'POST', signed: true, deviceKey, deviceId, body: { autoUntil: 0 } })
ok('设备可自行收回授权', revoked.status === 200)
const blocked2 = await call('/api/tasks', { method: 'POST', body: { deviceId, cmd: 'echo nope' }, headers: { 'x-requested-with': 'penagent' } })
ok('收回后再次被拒绝', blocked2.status === 409)

console.log('\n[8] API 令牌 + MCP')
const token = await call('/api/tokens', { method: 'POST', body: { name: 'smoke' }, headers: { 'x-requested-with': 'penagent' } })
ok('生成令牌', token.status === 201 && token.data?.token?.startsWith('pa_'), JSON.stringify(token.data))
const bearer = { authorization: `Bearer ${token.data.token}` }

const rpcInit = await call('/mcp', {
  method: 'POST',
  headers: bearer,
  body: { jsonrpc: '2.0', id: 1, method: 'initialize', params: { protocolVersion: '2024-11-05', capabilities: {}, clientInfo: { name: 'smoke', version: '0' } } }
})
ok('MCP initialize', rpcInit.data?.result?.serverInfo?.name === 'penagent', JSON.stringify(rpcInit.data))

const rpcTools = await call('/mcp', { method: 'POST', headers: bearer, body: { jsonrpc: '2.0', id: 2, method: 'tools/list' } })
ok('MCP tools/list 含 run_shell', (rpcTools.data?.result?.tools || []).some((t) => t.name === 'run_shell'))

const rpcDevices = await call('/mcp', {
  method: 'POST',
  headers: bearer,
  body: { jsonrpc: '2.0', id: 3, method: 'tools/call', params: { name: 'list_devices', arguments: {} } }
})
ok('MCP list_devices 能看到设备', rpcDevices.data?.result?.content?.[0]?.text?.includes(deviceId), JSON.stringify(rpcDevices.data).slice(0, 300))

console.log('\n[9] 任何账号都能用同一个控制码控制')
const other = await call('/api/auth/register', { method: 'POST', body: { email: `other_${rnd}@example.com`, password, inviteCode: INVITE } })
ok('第二个账号注册', other.status === 201, JSON.stringify(other.data))
const otherDevices = await call('/api/devices')
ok('未输入控制码前看不到设备', otherDevices.data?.devices?.length === 0, JSON.stringify(otherDevices.data))
const otherClaim = await call('/api/access', { method: 'POST', body: { code }, headers: { 'x-requested-with': 'penagent' } })
ok('同一个控制码对第二个账号同样有效', otherClaim.status === 200 && otherClaim.data?.device?.id === deviceId)
const otherList = await call('/api/devices')
ok('第二个账号现在能看到设备', otherList.data?.devices?.length === 1)

console.log(`\n结果: ${failures === 0 ? '全部通过' : `${failures} 项失败`}\n`)
process.exit(failures === 0 ? 0 : 1)
