#!/usr/bin/env node
/* 打包前生成页面注册与功能开关；反馈页源码始终保留。
 * 同时把版本号同步到 src/services/version.js —— 版本号的【单一来源】是
 * ui/package.json, 任何地方都不必再手改第二处。 */
import fs from 'node:fs'
import path from 'node:path'
import { fileURLToPath } from 'node:url'

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..')
const appJsonPath = path.join(root, 'src', 'app.json')
const featurePath = path.join(root, 'src', 'services', 'features.js')
const pkgPath = path.join(root, 'package.json')
const versionPath = path.join(root, 'src', 'services', 'version.js')
const config = JSON.parse(fs.readFileSync(path.join(root, 'build.config.json'), 'utf8'))

function enabled(value, fallback) {
  if (value === undefined || value === '') return fallback
  if (/^(1|true|yes|on)$/i.test(String(value))) return true
  if (/^(0|false|no|off)$/i.test(String(value))) return false
  throw new Error('WIFI_LOGIN_FEEDBACK 只接受 1/0、true/false、yes/no、on/off')
}

const feedback = enabled(process.env.WIFI_LOGIN_FEEDBACK, config.feedback === true)
const app = JSON.parse(fs.readFileSync(appJsonPath, 'utf8'))
app.pages = app.pages || {}
if (feedback) app.pages.feedback = 'pages/feedback/feedback.vue'
else delete app.pages.feedback
fs.writeFileSync(appJsonPath, JSON.stringify(app, null, 2) + '\n')
fs.writeFileSync(featurePath,
  '/* 由 scripts/configure.mjs 在打包前生成；默认不编译反馈页和主页入口。 */\n' +
  'export const FEEDBACK_ENABLED = ' + String(feedback) + '\n')
console.log('[configure] feedback=' + feedback + ' (WIFI_LOGIN_FEEDBACK=1 可显式开启)')

/*
 * 版本号同步: package.json 是唯一来源, version.js 由本脚本生成。
 * 以前要手工改两处 (package.json + version.js), 漏改一处就会出现
 * "关于页显示 1.1.6 但包名是 1.1.7" 这类不一致。
 * CI 在 tag 构建时先把 tag 版本写进 package.json (scripts/set-version.mjs),
 * 这里再把它同步到 version.js, 于是发版只需打 tag, 不必手改任何版本文件。
 */
const pkg = JSON.parse(fs.readFileSync(pkgPath, 'utf8'))
const version = String(pkg.version || '').trim()
const appid = String(pkg.appid || '').trim()
if (!version) throw new Error('ui/package.json 缺少 version')
if (!appid) throw new Error('ui/package.json 缺少 appid')
fs.writeFileSync(versionPath,
  '/* 由 scripts/configure.mjs 在打包前生成; 请勿手改。\n' +
  ' * 唯一来源是 ui/package.json 的 version/appid 字段。 */\n' +
  'export const APP_VERSION = ' + JSON.stringify(version) + '\n' +
  'export const APP_ID = ' + JSON.stringify(appid) + '\n')
console.log('[configure] version=' + version + ' appid=' + appid + ' (已同步到 src/services/version.js)')
