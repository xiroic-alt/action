import fs from 'node:fs'
import path from 'node:path'
import { config } from './config.js'
import { log } from './log.js'

function ensureDir(dir) {
  fs.mkdirSync(dir, { recursive: true, mode: 0o700 })
}

/**
 * 持久化只放"下次启动还需要"的数据：设备登记表与绑定关系。
 * 任务/日志全是内存 + 审计文件，不落结构化 DB（设备侧写入量小，也便于备份）。
 */
class JsonStore {
  constructor(file, defaults) {
    this.file = file
    this.data = defaults
    this.timer = null
  }

  load() {
    try {
      this.data = JSON.parse(fs.readFileSync(this.file, 'utf8'))
    } catch (err) {
      if (err.code !== 'ENOENT') log.warn(`读取 ${this.file} 失败，使用空状态: ${err.message}`)
    }
    return this.data
  }

  /** 合并写：100ms 内的多次改动只落一次盘，避免频繁 IO。 */
  touch() {
    if (this.timer) return
    this.timer = setTimeout(() => {
      this.timer = null
      this.flush()
    }, 100)
  }

  flush() {
    const tmp = `${this.file}.tmp`
    try {
      fs.writeFileSync(tmp, JSON.stringify(this.data, null, 2), { mode: 0o600 })
      fs.renameSync(tmp, this.file)
    } catch (err) {
      log.error(`写 ${this.file} 失败: ${err.message}`)
    }
  }
}

export const dataDir = config.dataDir
ensureDir(dataDir)

export const db = new JsonStore(path.join(dataDir, 'state.json'), {
  users: {},
  sessions: {},
  tokens: {},
  devices: {},
  /* 控制码：设备申请、账号认领，过期即失效 */
  pairs: {}
})
db.load()
/* 老版本 state.json 可能缺字段，补齐后再落盘，避免首启 500 */
for (const key of ['users', 'sessions', 'tokens', 'devices', 'pairs']) {
  if (!db.data[key] || typeof db.data[key] !== 'object') db.data[key] = {}
}

/** 审计日志：JSONL + 按大小轮转，保证长期运行不把磁盘写满。 */
export class Audit {
  constructor(file, maxBytes, keep) {
    this.file = file
    this.maxBytes = maxBytes
    this.keep = keep
    this.size = 0
    try {
      this.size = fs.statSync(file).size
    } catch {
      this.size = 0
    }
  }

  write(entry) {
    const line = `${JSON.stringify({ at: new Date().toISOString(), ...entry })}\n`
    this.size += Buffer.byteLength(line)
    if (this.size > this.maxBytes) this.rotate()
    fs.appendFile(this.file, line, { mode: 0o600 }, (err) => {
      if (err) log.warn(`审计写入失败: ${err.message}`)
    })
  }

  rotate() {
    try {
      for (let i = this.keep - 1; i >= 1; i -= 1) {
        const from = `${this.file}.${i}`
        if (fs.existsSync(from)) fs.renameSync(from, `${this.file}.${i + 1}`)
      }
      if (fs.existsSync(this.file)) fs.renameSync(this.file, `${this.file}.1`)
      this.size = 0
    } catch (err) {
      log.warn(`审计轮转失败: ${err.message}`)
    }
  }

  tail(count = 100) {
    try {
      const text = fs.readFileSync(this.file, 'utf8')
      return text.trim().split('\n').slice(-count).map((l) => {
        try { return JSON.parse(l) } catch { return { raw: l } }
      })
    } catch {
      return []
    }
  }
}

export const audit = new Audit(
  path.join(dataDir, 'audit.jsonl'),
  config.limits.auditMaxBytes,
  config.limits.auditKeep
)
