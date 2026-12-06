#!/usr/bin/env node
/*
 * 设置应用版本号 —— 版本号的【单一入口】。
 *
 * 用法:
 *   node scripts/set-version.mjs 1.1.7      # 指定版本
 *   node scripts/set-version.mjs --from-tag # 从 git 标签取 (refs/tags/v1.1.7 -> 1.1.7)
 *   node scripts/set-version.mjs             # 不改版本, 只把现有版本同步到 version.js
 *
 * 作用:
 *   1) 写 ui/package.json 的 version —— 这是版本号的唯一来源;
 *   2) 同步 ui/src/services/version.js (打包时 configure.mjs 也会再同步一次, 幂等);
 *   3) 校验 CHANGELOG.md 里有没有对应版本段 —— 没有就提醒, 避免发版漏写更新日志。
 *
 * 以前版本号要手工改 package.json / version.js / CHANGELOG 三处, 漏改就出现
 * "关于页版本与包名不一致"。现在: 开发者只改 package.json, 或直接打 tag 由 CI 自动决定。
 */
import fs from 'node:fs'
import path from 'node:path'
import { execSync } from 'node:child_process'
import { fileURLToPath } from 'node:url'

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..')
const pkgPath = path.join(root, 'ui', 'package.json')
const versionPath = path.join(root, 'ui', 'src', 'services', 'version.js')
const changelogPath = path.join(root, 'CHANGELOG.md')

/* 允许 3 段(x.y.z, 正式版)与 4 段(x.y.z.w, 测试版) */
const SEMVER = /^\d+\.\d+\.\d+(\.\d+)?$/

function readPkg() {
  return JSON.parse(fs.readFileSync(pkgPath, 'utf8'))
}

function writePkg(pkg) {
  fs.writeFileSync(pkgPath, JSON.stringify(pkg, null, 2) + '\n')
}

function writeVersionFile(pkg) {
  fs.writeFileSync(versionPath,
    '/* 由 scripts/configure.mjs 在打包前生成; 请勿手改。\n' +
    ' * 唯一来源是 ui/package.json 的 version/appid 字段。 */\n' +
    'export const APP_VERSION = ' + JSON.stringify(pkg.version) + '\n' +
    'export const APP_ID = ' + JSON.stringify(pkg.appid) + '\n')
}

function versionFromTag() {
  /* 优先用 CI 注入的标签, 退回读 git 描述 */
  const ref = process.env.GITHUB_REF || ''
  if (ref.startsWith('refs/tags/v')) return ref.slice('refs/tags/v'.length)
  try {
    const tag = execSync('git describe --tags --exact-match 2>/dev/null', {
      cwd: root, encoding: 'utf8',
    }).trim()
    if (tag) return tag.replace(/^v/, '')
  } catch (e) {}
  return ''
}

const args = process.argv.slice(2)
let version = ''
if (args[0] === '--from-tag') {
  version = versionFromTag()
  if (!version) {
    console.error('[set-version] 找不到版本标签 (GITHUB_REF 不是 refs/tags/v*, 也不是 tag 检出)')
    process.exit(1)
  }
} else if (args[0]) {
  version = String(args[0]).trim()
}

const pkg = readPkg()
if (version) {
  if (!SEMVER.test(version)) {
    console.error('[set-version] 版本号格式应为 x.y.z, 收到: ' + version)
    process.exit(1)
  }
  if (pkg.version !== version) {
    console.log('[set-version] ' + pkg.version + ' -> ' + version)
    pkg.version = version
    writePkg(pkg)
  } else {
    console.log('[set-version] 版本已是 ' + version)
  }
}
writeVersionFile(pkg)

/* 提醒 CHANGELOG 是否缺对应版本段 (只提醒, 不阻断构建) */
if (fs.existsSync(changelogPath)) {
  const text = fs.readFileSync(changelogPath, 'utf8')
  const has = new RegExp('^##\\s*\\[' + pkg.version.replace(/\./g, '\\.') + '\\]', 'm').test(text)
  if (!has) {
    console.warn('[set-version] 提醒: CHANGELOG.md 里没有 [' + pkg.version + '] 版本段, 发版说明会是空的')
  }
}

console.log('[set-version] version=' + pkg.version + ' appid=' + pkg.appid)
