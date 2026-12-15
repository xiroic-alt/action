// Agent 客户端配置：/userdisk/agent/cfg.json
import { bilinet } from './native.js'

const DIR = '/userdisk/agent'
const PATH = DIR + '/cfg.json'
export const DEFAULTS = {
  url: 'http://42.193.19.55:31966',
  token: '',
  model: '',
  permission: 'auto',
  workspace: 'agent-ws',
  customModels: [],
  lastSession: '',
  timeout: 600
}

export function loadCfg() {
  try {
    const raw = bilinet.readFile(PATH)
    if (raw) return Object.assign({}, DEFAULTS, JSON.parse(raw))
  } catch (e) {
    console.warn('[cfg] load failed: ' + (e && e.message ? e.message : e))
  }
  return Object.assign({}, DEFAULTS)
}

export function saveCfg(cfg) {
  const data = {
    url: String(cfg.url || '').trim().replace(/\/+$/, ''),
    token: String(cfg.token || '').trim(),
    model: String(cfg.model || '').trim(),
    permission: String(cfg.permission || 'auto').trim(),
    workspace: String(cfg.workspace || 'agent-ws').trim(),
    customModels: Array.isArray(cfg.customModels) ? cfg.customModels.slice(0, 30) : [],
    lastSession: String(cfg.lastSession || '').trim(),
    timeout: Number(cfg.timeout) || DEFAULTS.timeout
  }
  try {
    bilinet.mkdirs(DIR)
    bilinet.writeFile(PATH, JSON.stringify(data))
    return data
  } catch (e) {
    console.warn('[cfg] save failed: ' + (e && e.message ? e.message : e))
    return null
  }
}
