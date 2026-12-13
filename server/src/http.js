import { config } from './config.js'

export class HttpError extends Error {
  constructor(status, message) {
    super(message)
    this.status = status
  }
}

export function sendJson(res, status, body) {
  const text = JSON.stringify(body)
  const buf = Buffer.from(text, 'utf8')
  res.writeHead(status, {
    'content-type': 'application/json; charset=utf-8',
    'content-length': buf.length,
    'cache-control': 'no-store'
  })
  res.end(buf)
}

export function sendEmpty(res, status) {
  res.writeHead(status, { 'cache-control': 'no-store' })
  res.end()
}

/** 读请求体；超过上限直接断开，避免把内存吃满。 */
export function readBody(req, limit = config.limits.maxBodyBytes) {
  return new Promise((resolve, reject) => {
    let size = 0
    const chunks = []
    req.on('data', (chunk) => {
      size += chunk.length
      if (size > limit) {
        reject(new HttpError(413, '请求体过大'))
        req.destroy()
        return
      }
      chunks.push(chunk)
    })
    req.on('end', () => resolve(Buffer.concat(chunks)))
    req.on('error', reject)
  })
}

export async function readJson(req, limit) {
  const buf = await readBody(req, limit)
  if (buf.length === 0) return {}
  try {
    return JSON.parse(buf.toString('utf8'))
  } catch {
    throw new HttpError(400, 'JSON 解析失败')
  }
}

/**
 * 极简路由：只支持等长路径与 :param 段。
 * 项目不需要通配/正则，保持可读优先。
 */
export class Router {
  constructor() {
    this.routes = []
  }

  add(method, pattern, handler) {
    this.routes.push({ method, parts: pattern.split('/').filter(Boolean), handler, pattern })
    return this
  }

  get(pattern, handler) { return this.add('GET', pattern, handler) }
  post(pattern, handler) { return this.add('POST', pattern, handler) }
  delete(pattern, handler) { return this.add('DELETE', pattern, handler) }

  match(method, pathname) {
    const parts = pathname.split('/').filter(Boolean)
    let preflight = null
    for (const route of this.routes) {
      if (route.parts.length !== parts.length) continue
      const params = {}
      let ok = true
      for (let i = 0; i < parts.length; i += 1) {
        const pat = route.parts[i]
        if (pat.startsWith(':')) params[pat.slice(1)] = decodeURIComponent(parts[i])
        else if (pat !== parts[i]) { ok = false; break }
      }
      if (!ok) continue
      if (route.method === method) return { handler: route.handler, params }
      if (route.method === 'GET' && method === 'HEAD') return { handler: route.handler, params, head: true }
      preflight = new HttpError(405, `${method} 不支持 ${pathname}`)
    }
    return preflight ? { error: preflight } : null
  }
}
