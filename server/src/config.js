import crypto from 'node:crypto'
import path from 'node:path'
import { fileURLToPath } from 'node:url'

const here = path.dirname(fileURLToPath(import.meta.url))
const repoRoot = path.resolve(here, '../..')

function num(value, fallback) {
  const n = Number(value)
  return Number.isFinite(n) && n > 0 ? n : fallback
}

/**
 * 配置全部来自环境变量，仓库里不放任何密钥。
 * systemd 单元（deploy/penagent.service）里给出示例。
 */
export const config = {
  host: process.env.PENAGENT_HOST || '127.0.0.1',
  port: num(process.env.PENAGENT_PORT, 8730),
  dataDir: process.env.PENAGENT_DATA || path.join(repoRoot, 'data'),
  publicDir: path.join(here, '../public'),
  /* 控制台登录口令；为空时进程启动生成一个并打印到日志（只适合本地调试） */
  adminToken: process.env.PENAGENT_ADMIN_TOKEN || '',
  /* 设备侧访问的对外地址，仅用于控制台展示与文档；留空则按请求 Host 推断 */
  publicUrl: process.env.PENAGENT_PUBLIC_URL || '',
  sessionTtlMs: num(process.env.PENAGENT_SESSION_TTL_HOURS, 24) * 3600 * 1000,
  pairCodeTtlMs: num(process.env.PENAGENT_PAIR_TTL_SEC, 300) * 1000,
  limits: {
    /* 单条命令的默认超时与输出上限（设备端与服务器端各校验一次） */
    cmdTimeoutMs: num(process.env.PENAGENT_CMD_TIMEOUT_MS, 60000),
    maxOutputBytes: num(process.env.PENAGENT_MAX_OUTPUT, 64 * 1024),
    /* 长轮询挂起时间，必须小于反向代理的 read timeout */
    pollHoldMs: num(process.env.PENAGENT_POLL_HOLD_MS, 20000),
    maxBodyBytes: 512 * 1024,
    /* 审计日志轮转：单文件上限与保留份数 */
    auditMaxBytes: num(process.env.PENAGENT_AUDIT_MAX_BYTES, 4 * 1024 * 1024),
    auditKeep: num(process.env.PENAGENT_AUDIT_KEEP, 4)
  },
  ai: {
    baseUrl: (process.env.PENAGENT_AI_BASE_URL || 'http://127.0.0.1:3000/v1').replace(/\/+$/, ''),
    apiKey: process.env.PENAGENT_AI_KEY || '',
    model: process.env.PENAGENT_AI_MODEL || 'gpt-4o-mini',
    maxTurns: num(process.env.PENAGENT_AI_MAX_TURNS, 6),
    timeoutMs: num(process.env.PENAGENT_AI_TIMEOUT_MS, 90000)
  },
  /* 高危命令默认要控制台二次确认；置 1 后 AI 可以直接下发（不建议） */
  autoApproveDangerous: process.env.PENAGENT_AUTO_APPROVE === '1',
  /* 公开服务的账号策略 */
  registration: {
    /* open = 任何人可注册；closed = 只能由管理员开号；invite = 需要邀请码 */
    mode: process.env.PENAGENT_SIGNUP || 'invite',
    inviteCode: process.env.PENAGENT_INVITE_CODE || '',
    maxUsers: num(process.env.PENAGENT_MAX_USERS, 200),
    maxTokensPerUser: num(process.env.PENAGENT_MAX_TOKENS, 10),
    maxDevicesPerUser: num(process.env.PENAGENT_MAX_DEVICES, 10),
    maxLoginFails: num(process.env.PENAGENT_MAX_LOGIN_FAILS, 5),
    lockMs: num(process.env.PENAGENT_LOCK_MINUTES, 15) * 60 * 1000,
    /* 首次启动时自动创建的管理员账号（可选） */
    bootstrapAdmin: {
      email: process.env.PENAGENT_ADMIN_EMAIL || '',
      password: process.env.PENAGENT_ADMIN_PASSWORD || ''
    }
  },
  /* 让设备端给出可读提示：单条命令最长多久、输出多大 */
  deviceHints: {
    timeoutSec: Math.round(num(process.env.PENAGENT_CMD_TIMEOUT_MS, 60000) / 1000),
    maxOutputKb: Math.round(num(process.env.PENAGENT_MAX_OUTPUT, 64 * 1024) / 1024)
  }
}

export function ensureAdminToken(logger) {
  if (config.adminToken) return config.adminToken
  config.adminToken = crypto.randomBytes(9).toString('base64url')
  logger.warn(`未设置 PENAGENT_ADMIN_TOKEN，本次启动临时口令: ${config.adminToken}`)
  return config.adminToken
}
