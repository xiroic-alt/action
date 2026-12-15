// Agent 客户端的最小静态校验：app.json 结构、页面存在、关键服务可解析。
import fs from 'node:fs'
import path from 'node:path'

const ui = path.resolve('ui')
let bad = 0
const ok = (cond, msg) => {
  if (!cond) { console.log('BAD  ' + msg); bad++ } else { console.log('ok   ' + msg) }
}

const appJson = JSON.parse(fs.readFileSync(path.join(ui, 'src/app.json'), 'utf8'))
const pages = Object.keys(appJson.pages || {})
ok(pages.length >= 1, 'app.json 至少注册一个页面')
for (const key of pages) {
  const file = path.join(ui, 'src', appJson.pages[key])
  ok(fs.existsSync(file), 'page ' + key + ' exists')
}

const pkg = JSON.parse(fs.readFileSync(path.join(ui, 'package.json'), 'utf8'))
ok(/^[0-9]+$/.test(String(pkg.appid || '')), 'appid numeric')
ok(!!pkg.version, 'version set')
ok(!!(pkg.scripts && pkg.scripts.package), 'package script present')

for (const rel of ['src/services/cfg.js', 'src/services/agent.js', 'src/services/native.js']) {
  ok(fs.existsSync(path.join(ui, rel)), rel + ' exists')
}

const index = fs.readFileSync(path.join(ui, 'src/pages/index/index.vue'), 'utf8')
ok(index.includes('startTask'), 'index.vue calls startTask')
ok(index.includes('loadCfg'), 'index.vue reads config')

console.log(bad === 0 ? 'agent checks passed' : bad + ' failed')
process.exit(bad === 0 ? 0 : 1)
