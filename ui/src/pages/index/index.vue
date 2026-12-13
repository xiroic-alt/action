<template>
  <div class="pg">
    <!-- 顶栏 -->
    <div class="bar">
      <div class="brandbox">
        <div class="dot" :class="online ? 'doton' : 'dotoff'"></div>
        <text class="brandtext">PenAgent</text>
        <text class="devtext">{{ deviceLabel }}</text>
      </div>
      <div class="barbtns">
        <div class="btn" @click="openTasks"><text class="btntext">任务</text></div>
        <div class="btn" @click="openSettings"><text class="btntext">设置</text></div>
      </div>
    </div>

    <div class="body">
      <!-- 左：绑定 / 控制码 -->
      <div class="card left">
        <text class="cardtitle">远程控制码</text>
        <div class="boundbox" v-if="bound">
          <text class="boundname">{{ deviceName }}</text>
          <text class="boundid">{{ deviceId }}</text>
          <text class="boundhint">已绑定，等待网页控制台下发的命令</text>
        </div>
        <div class="pairbox" v-else>
          <text class="codebig" v-if="code">{{ code }}</text>
          <text class="codebig codeempty" v-else>------</text>
          <div class="pairrow">
            <div class="btn primary" @click="getCode">
              <text class="btntext white">{{ code ? '刷新控制码' : '获取控制码' }}</text>
            </div>
            <text class="pairlimit" v-if="pairExpireText">{{ pairExpireText }}</text>
          </div>
          <text class="pairhint">在网页控制台输入这 6 位数字完成绑定</text>
        </div>
      </div>

      <!-- 右：授权时间 -->
      <div class="card right">
        <div class="authhead">
          <text class="cardtitle">授权时间</text>
          <text class="authstate" :class="authing ? 'authon' : 'authoff'">{{ authStateText }}</text>
        </div>

        <!-- 风险说明：必须一眼看得到 -->
        <div class="warnbox">
          <text class="warntitle">开启即等于交出临时的完整控制权</text>
          <text class="warntext">授权期间，任何持有你的接入令牌的 AI 工具都能在这台词典笔上直接执行任意命令（删除文件、修改系统配置、重启设备等），不会再逐条询问你。只在需要时开启，用完立即收回；切到后台会自动收回。</text>
        </div>

        <div class="presetrow" v-if="!authing">
          <div class="preset" v-for="(m, i) in presets" :key="i" @click="grant(m)">
            <text class="presettext">{{ presetLabel(m) }}</text>
          </div>
        </div>

        <div class="customrow" v-if="!authing">
          <input class="custominput" type="text" placeholder="自定义分钟数" :value="customMinutes" @input="onCustomInput" />
          <div class="btn primary" @click="grantCustom"><text class="btntext white">按此授权</text></div>
        </div>

        <div class="remainbox" v-if="authing">
          <text class="remain">{{ remainText }}</text>
          <div class="progress"><div class="progressfill" :style="{ width: progressPercent + '%' }"></div></div>
          <div class="btn danger" @click="revoke"><text class="btntext white">立即收回授权</text></div>
        </div>
      </div>
    </div>

    <div class="footbar">
      <text class="foottext">{{ statusText }}</text>
    </div>
  </div>
</template>

<script>
import { BasePage } from '../../base-page.js'
import {
  init, binding, requestPairCode, pairState,
  setAuthMinutes, clearAuth, authRemainingSec, authMinutes,
  startLoop, stopLoop, nativeReady, nativeError
} from '../../services/bridge.js'

const PRESETS = [15, 60, 480]

export default {
  name: 'index',
  extends: BasePage,
  data() {
    return {
      bound: false,
      online: false,
      deviceId: '',
      deviceName: '未绑定',
      baseUrl: '',
      code: '',
      pairExpireAt: 0,
      authing: false,
      remainSec: 0,
      realMinutes: 0,
      customMinutes: '',
      presets: PRESETS,
      statusText: '就绪'
    }
  },
  computed: {
    deviceLabel() {
      return this.bound ? this.deviceName : '未绑定'
    },
    authStateText() {
      return this.authing ? '授权中 · 免逐条确认' : '未授权 · 命令会被拒绝'
    },
    remainText() {
      return '剩余 ' + this.formatSec(this.remainSec)
    },
    progressPercent() {
      if (!this.authing || !this.realMinutes) return 0
      return Math.max(0, Math.min(100, Math.round((this.remainSec / (this.realMinutes * 60)) * 100)))
    },
    pairExpireText() {
      if (!this.code || !this.pairExpireAt) return ''
      const left = Math.max(0, Math.round((this.pairExpireAt - Date.now()) / 1000))
      return left > 0 ? left + ' 秒内有效' : '已过期'
    }
  },
  methods: {
    onShow() {
      this.reload()
      this.every(this.tick, 1000)
    },
    onHide() {
      this.stopWork()
      this.dispose()
    },
    onUnload() {
      this.stopWork()
      this.dispose()
    },

    reload() {
      if (!nativeReady()) {
        this.statusText = '原生插件未加载：' + (nativeError() || 'libjsapi_penctl.so 缺失')
        return
      }
      /* 先 restore 本地配置，再读绑定快照 */
      init()
        .then(() => binding())
        .then((info) => {
          this.applyBinding(info)
          if (this.bound) this.startWork()
        })
        .catch((e) => { this.statusText = '读取配置失败：' + errText(e) })
    },

    applyBinding(info) {
      const b = info || {}
      this.bound = Boolean(b.bound)
      this.deviceId = b.deviceId || ''
      this.deviceName = b.deviceName || '词典笔'
      this.baseUrl = b.baseUrl || ''
      this.online = Boolean(b.bound)
    },

    /* ---------- 配对 ---------- */
    getCode() {
      if (!nativeReady()) return this.toast('原生插件未加载')
      if (!this.baseUrl) return this.toast('请先在设置里填写服务器地址')
      this.statusText = '正在申请控制码…'
      requestPairCode()
        .then((res) => {
          this.code = res.code
          this.pairExpireAt = res.expiresAt || 0
          this.statusText = '把控制码输入网页控制台'
          this.watchPair()
        })
        .catch((e) => this.toast('申请失败：' + errText(e)))
    },

    watchPair() {
      this.stopPairWatch()
      this.pairTimer = this.every(() => {
        if (!this.code) { this.stopPairWatch(); return }
        pairState()
          .then((res) => {
            if (res && res.status === 'claimed') {
              this.stopPairWatch()
              this.code = ''
              this.statusText = '绑定成功'
              this.reload()
            } else if (res && res.status === 'expired') {
              this.stopPairWatch()
              this.code = ''
              this.statusText = '控制码已过期，请重新获取'
            }
          })
          .catch(() => {})
      }, 2000)
    },

    stopPairWatch() {
      if (this.pairTimer) {
        clearInterval(this.pairTimer)
        this.pairTimer = null
      }
    },

    /* ---------- 授权 ---------- */
    presetLabel(minutes) {
      if (minutes < 60) return minutes + ' 分钟'
      return minutes / 60 + ' 小时'
    },
    grant(minutes) {
      this.applyGrant(Number(minutes))
    },
    grantCustom() {
      const n = parseInt(this.customMinutes, 10)
      if (!(n > 0) || n > 1440) return this.toast('请输入 1-1440 之间的分钟数')
      this.applyGrant(n)
    },
    onCustomInput(e) {
      this.customMinutes = (e && e.target && e.target.value) || ''
    },
    applyGrant(minutes) {
      if (!this.bound) return this.toast('请先绑定设备')
      setAuthMinutes(minutes)
      this.realMinutes = minutes
      this.authing = true
      this.remainSec = minutes * 60
      this.statusText = '已授权 ' + minutes + ' 分钟：期间命令免确认执行'
    },
    revoke() {
      clearAuth()
      this.authing = false
      this.remainSec = 0
      this.realMinutes = 0
      this.statusText = '已收回授权，命令会被拒绝'
    },

    /* ---------- 执行循环 ---------- */
    startWork() {
      if (!this.bound || this.worker) return
      const self = this
      startLoop(function (event) {
        if (event.type === 'state' && event.snapshot) {
          const snap = event.snapshot
          if (snap.state === 'executing' && snap.lastCmd) self.statusText = '执行：' + snap.lastCmd
          else if (snap.state === 'polling') self.statusText = self.statusText.indexOf('执行') === 0 ? self.statusText : '已连接，等待命令'
          else if (snap.state === 'error') self.statusText = '连接异常：' + (snap.lastError || '未知')
          self.online = snap.state !== 'error' && snap.state !== 'unbound'
        } else if (event.type === 'error') {
          self.statusText = '连接异常：' + event.message
          self.online = false
        }
      })
        .then((token) => { self.worker = token })
        .catch((e) => { self.statusText = '启动失败：' + errText(e) })
    },
    stopWork() {
      if (this.worker) {
        stopLoop()
        this.worker = null
      }
      this.stopPairWatch()
    },

    /* ---------- 计时 ---------- */
    tick() {
      const left = authRemainingSec()
      this.remainSec = left
      this.authing = left > 0
      if (left === 0 && this.statusText.indexOf('已授权') === 0) {
        this.statusText = '授权已到期，命令将被拒绝'
      }
    },

    /* ---------- 工具 ---------- */
    formatSec(sec) {
      const s = Math.max(0, sec)
      const h = Math.floor(s / 3600)
      const m = Math.floor((s % 3600) / 60)
      if (h > 0) return h + ' 小时 ' + m + ' 分'
      if (m > 0) return m + ' 分 ' + (s % 60) + ' 秒'
      return s + ' 秒'
    },
    toast(message) {
      this.statusText = message
    },
    openTasks() {
      $falcon.navTo('tasks')
    },
    openSettings() {
      $falcon.navTo('settings')
    }
  },
  created() {
    this.authing = authRemainingSec() > 0
    this.realMinutes = authMinutes()
  }
}

function errText(e) {
  return (e && e.message) ? e.message : String(e)
}
</script>

<style>
.pg { width: 100%; height: 100%; background-color: #0b0c0e; flex-direction: column; }
.bar {
  width: 100%; min-height: 48px; background-color: #14161a; flex-direction: row;
  align-items: center; justify-content: space-between; padding-left: 14px; padding-right: 10px;
}
.brandbox { flex-direction: row; align-items: center; }
.dot { width: 10px; height: 10px; border-radius: 5px; margin-right: 8px; }
.doton { background-color: #35c46b; }
.dotoff { background-color: #6b7480; }
.brandtext { color: #f2f4f8; font-size: 17px; font-weight: bold; margin-right: 10px; }
.devtext { color: #9aa4b2; font-size: 13px; }
.barbtns { flex-direction: row; }
.btn {
  background-color: #1a1d22; border-radius: 8px; padding: 8px 14px; margin-left: 8px;
  justify-content: center; align-items: center; border-width: 1px; border-color: #24272e;
}
.btn.primary { background-color: #4c9aff; border-color: #4c9aff; }
.btn.danger { background-color: #e5484d; border-color: #e5484d; }
.btntext { color: #d7dde6; font-size: 13px; }
.btntext.white { color: #06121f; font-weight: bold; }
.body { flex-grow: 1; flex-direction: row; padding: 10px; }
.card {
  background-color: #14161a; border-radius: 10px; padding: 12px; border-width: 1px; border-color: #24272e;
}
.card.left { width: 34%; margin-right: 10px; }
.card.right { flex-grow: 1; }
.cardtitle { color: #f2f4f8; font-size: 14px; font-weight: bold; }
.boundbox { margin-top: 8px; }
.boundname { color: #f2f4f8; font-size: 15px; }
.boundid { color: #6b7480; font-size: 11px; margin-top: 2px; }
.boundhint { color: #9aa4b2; font-size: 12px; margin-top: 6px; }
.pairbox { margin-top: 6px; }
.codebig { color: #4c9aff; font-size: 40px; font-weight: bold; letter-spacing: 6px; }
.codeempty { color: #2a2f37; }
.pairrow { flex-direction: row; align-items: center; margin-top: 8px; }
.pairlimit { color: #9aa4b2; font-size: 11px; margin-left: 8px; }
.pairhint { color: #9aa4b2; font-size: 12px; margin-top: 6px; }
.authhead { flex-direction: row; align-items: center; justify-content: space-between; }
.authstate { font-size: 12px; }
.authon { color: #ffb020; }
.authoff { color: #6b7480; }
.warnbox {
  background-color: #1d1810; border-width: 1px; border-color: #3a2f18; border-radius: 8px;
  padding: 8px 10px; margin-top: 8px;
}
.warntitle { color: #ffcf8a; font-size: 12px; font-weight: bold; }
.warntext { color: #c9a978; font-size: 11px; margin-top: 3px; line-height: 16px; }
.presetrow { flex-direction: row; margin-top: 10px; }
.preset {
  background-color: #1a1d22; border-radius: 8px; padding: 8px 12px; margin-right: 8px;
  border-width: 1px; border-color: #24272e;
}
.presettext { color: #d7dde6; font-size: 12px; }
.customrow { flex-direction: row; align-items: center; margin-top: 10px; }
.custominput {
  width: 140px; height: 34px; background-color: #0e1014; color: #f2f4f8;
  border-radius: 8px; border-width: 1px; border-color: #24272e; font-size: 13px;
  margin-right: 8px; padding-left: 8px;
}
.remainbox { margin-top: 10px; }
.remain { color: #ffb020; font-size: 13px; }
.progress { height: 6px; background-color: #0e1014; border-radius: 3px; margin-top: 6px; }
.progressfill { height: 6px; background-color: #35c46b; border-radius: 3px; }
.footbar {
  width: 100%; min-height: 26px; background-color: #101216; align-items: center;
  justify-content: center; padding-left: 12px; padding-right: 12px;
}
.foottext { color: #6b7480; font-size: 11px; }
</style>
