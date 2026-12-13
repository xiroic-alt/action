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
      <!-- 左：控制码 -->
      <div class="card cardleft">
        <text class="cardtitle">远程控制码</text>
        <text class="codebig">{{ code || '------' }}</text>
        <text class="pairhint">任何账号在网页控制台输入这 6 位，就能控制这台笔</text>
        <div class="btn btnprimary rebtn" @click="enrollNow">
          <text class="btntext btntextwhite">{{ code ? '重新登记' : '联网登记' }}</text>
        </div>
      </div>

      <!-- 右：授权时间 -->
      <div class="card cardright">
        <div class="authhead">
          <text class="cardtitle">授权时间</text>
          <text class="authstate" :class="authing ? 'authon' : 'authoff'">{{ authStateText }}</text>
        </div>

        <div class="warnbox">
          <text class="warntitle">开启即交出临时完整控制权</text>
          <text class="warntext">授权期内，任何拿到控制码的账号 / AI 都能直接执行任意命令，不再逐条确认；App 切后台也会继续接受命令。到期或手动收回即失效。</text>
        </div>

        <div class="presetrow" v-if="!authing">
          <div class="preset" @click="grant(15)"><text class="presettext">15 分钟</text></div>
          <div class="preset" @click="grant(60)"><text class="presettext">1 小时</text></div>
          <div class="preset" @click="grant(480)"><text class="presettext">8 小时</text></div>
          <div class="custominput" @click="editCustom">
            <text class="customtext" v-if="customMinutes">{{ customMinutes }}</text>
            <text class="customtext dim" v-else>自定义</text>
          </div>
          <div class="btn grant" @click="grantCustom"><text class="btntext">执行</text></div>
        </div>

        <div class="remainbox" v-if="authing">
          <text class="remain">{{ remainText }}</text>
          <div class="progress"><div class="progressfill" :style="{ width: progressPercent + '%' }"></div></div>
          <div class="btn btndanger revokebtn" @click="revoke"><text class="btntext btntextwhite">立即收回授权</text></div>
        </div>
      </div>
    </div>

    <div class="footbar">
      <text class="foottext">{{ statusText }}</text>
    </div>
  </div>
</template>

<script>
import { SystemIme } from '../../services/ime.js'
import {
  init, binding, enroll, setAuthMinutes, clearAuth, authRemainingSec, authMinutes,
  startLoop, stopLoop, nativeReady, nativeError
} from '../../services/bridge.js'

export default {
  name: 'index',
  data() {
    return {
      code: '',
      deviceName: '词典笔',
      baseUrl: '',
      online: false,
      registered: false,
      authing: false,
      remainSec: 0,
      realMinutes: 0,
      customMinutes: '',
      statusText: 'v4-初始'
    }
  },
  computed: {
    deviceLabel() {
      return this.registered ? this.deviceName : '未登记'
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
    }
  },
  methods: {
    /* 实测：这台固件上这条启动路径里 onShow / mounted 都不会被回调，
     * 只有 created 一定会执行，所以入口放这里。 */
    onShow() {
      this.reload()
      if (!this.timer) this.timer = setInterval(() => this.tick(), 1000)
    },
    onHide() {
      if (this.ime) this.ime.cancel()
      /* 注意：这里不停 worker —— 后台也要能继续接命令 */
      this.dispose()
    },
    onUnload() {
      if (this.ime) { this.ime.destroy(); this.ime = null }
      /* 页面被销毁不代表设备离线：worker 在 native 线程里继续跑 */
    },

    reload() {
      if (!nativeReady()) {
        this.statusText = '原生插件未加载：' + (nativeError() || 'libjsapi_penctl.so 缺失')
        return
      }
      this.statusText = 'v4-开始 init'
      try {
      init()
        .then(() => { this.statusText = 'v4-init 完成'; return binding() })
        .then((info) => {
          this.statusText = 'v4-快照 bound=' + (info && info.bound) + ' code=' + (info && info.code)
          this.applyBinding(info)
          if (this.registered) this.startWork()
          else this.statusText = '登记失败：' + (info.error || '检查网络后点「联网登记」')
        })
        .catch((e) => {
          try { console.error('[penagent] reload failed: ' + errText(e)) } catch (x) {}
          this.statusText = '连接失败：' + errText(e)
        })
      } catch (e) {
        try { console.error('[penagent] reload threw: ' + errText(e)) } catch (x) {}
        this.statusText = '初始化异常：' + errText(e)
      }
    },

    applyBinding(info) {
      const b = info || {}
      this.registered = Boolean(b.bound)
      this.code = b.code || ''
      this.deviceName = b.deviceName || '词典笔'
      this.baseUrl = b.baseUrl || ''
      this.online = Boolean(b.bound)
      if (this.registered) this.statusText = '已登记，控制码 ' + this.code
    },

    enrollNow() {
      if (!nativeReady()) return this.toast('原生插件未加载')
      this.statusText = '正在登记…'
      enroll()
        .then(() => { this.statusText = 'v4-init 完成'; return binding() })
        .then((info) => {
          this.statusText = 'v4-快照 bound=' + (info && info.bound) + ' code=' + (info && info.code)
          this.applyBinding(info)
          if (this.registered) this.startWork()
        })
        .catch((e) => this.toast('登记失败：' + errText(e)))
    },

    /* ---------- 授权 ---------- */
    grant(minutes) {
      this.applyGrant(Number(minutes))
    },
    grantCustom() {
      const n = parseInt(this.customMinutes, 10)
      if (!(n > 0) || n > 1440) return this.toast('请输入 1-1440 之间的分钟数')
      this.applyGrant(n)
    },
    editCustom() {
      const self = this
      if (!this.ime) this.ime = new SystemIme()
      this.ime.open({
        text: String(this.customMinutes || ''),
        placeholder: '分钟数 1-1440',
        maxlength: 4,
        enterButtonText: '确定'
      }).then(function (v) {
        if (v === null || v === undefined) return
        self.customMinutes = String(v).replace(/\D/g, '').slice(0, 4)
      })
    },
    applyGrant(minutes) {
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
      if (this.worker) return
      const self = this
      startLoop(function (event) {
        if (event.type === 'state' && event.snapshot) {
          const snap = event.snapshot
          if (snap.state === 'executing' && snap.lastCmd) self.statusText = '执行：' + snap.lastCmd
          else if (snap.state === 'polling') self.online = true
          else if (snap.state === 'error') { self.online = false; self.statusText = '连接异常：' + (snap.lastError || '未知') }
        } else if (event.type === 'error') {
          self.online = false
          self.statusText = '连接异常：' + event.message
        }
      })
        .then((token) => { self.worker = token })
        .catch((e) => { self.statusText = '启动失败：' + errText(e) })
    },
    stopWork() {
      if (this.worker) { stopLoop(); this.worker = null }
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

    formatSec(sec) {
      const s = Math.max(0, sec)
      const h = Math.floor(s / 3600)
      const m = Math.floor((s % 3600) / 60)
      if (h > 0) return h + ' 小时 ' + m + ' 分'
      if (m > 0) return m + ' 分 ' + (s % 60) + ' 秒'
      return s + ' 秒'
    },
    toast(message) { this.statusText = message },
    openTasks() { $falcon.navTo('tasks') },
    openSettings() { $falcon.navTo('settings') }
  },
  created() {
    this.ime = null
    this.worker = null
    this.authing = authRemainingSec() > 0
    this.realMinutes = authMinutes()
    this.statusText = 'v5-created'
    /* 延后一拍：created 阶段 $el 还没挂好，直接跑网络会踩到渲染竞态 */
    const self = this
    setTimeout(function () { self.reload() }, 0)
    this.timer = setInterval(function () { self.tick() }, 1000)
  }
}

function errText(e) {
  return (e && e.message) ? e.message : String(e)
}
</script>

<style>
.pg { width: 100%; height: 100%; background-color: #0b0c0e; flex-direction: column; }
.bar {
  width: 100%; height: 44px; background-color: #14161a; flex-direction: row;
  align-items: center; justify-content: space-between; padding-left: 12px; padding-right: 8px;
}
.brandbox { flex-direction: row; align-items: center; }
.dot { width: 9px; height: 9px; border-radius: 5px; margin-right: 7px; }
.doton { background-color: #35c46b; }
.dotoff { background-color: #6b7480; }
.brandtext { color: #f2f4f8; font-size: 16px; font-weight: bold; margin-right: 8px; }
.devtext { color: #9aa4b2; font-size: 12px; }
.barbtns { flex-direction: row; }
.btn {
  background-color: #1a1d22; border-radius: 7px; padding: 7px 13px; margin-left: 6px;
  justify-content: center; align-items: center; border-width: 1px; border-color: #24272e;
}
.btnprimary { background-color: #4c9aff; border-color: #4c9aff; }
.btndanger { background-color: #e5484d; border-color: #e5484d; }
.btntext { color: #d7dde6; font-size: 12px; }
.btntextwhite { color: #06121f; font-weight: bold; }
.body { flex-grow: 1; flex-direction: row; padding: 8px; }
.card {
  background-color: #14161a; border-radius: 9px; padding: 9px 10px;
  border-width: 1px; border-color: #24272e;
}
.cardleft { width: 32%; margin-right: 8px; }
.cardright { flex-grow: 1; flex-shrink: 1; }
.cardtitle { color: #f2f4f8; font-size: 13px; font-weight: bold; }
.codebig { color: #4c9aff; font-size: 30px; font-weight: bold; letter-spacing: 3px; margin-top: 4px; }
.pairhint { color: #9aa4b2; font-size: 10px; margin-top: 3px; line-height: 14px; }
.rebtn { margin-top: 6px; align-self: flex-start; }
.authhead { flex-direction: row; align-items: center; justify-content: space-between; }
.authstate { font-size: 11px; }
.authon { color: #ffb020; }
.authoff { color: #6b7480; }
.warnbox {
  background-color: #1d1810; border-width: 1px; border-color: #3a2f18; border-radius: 7px;
  padding: 6px 8px; margin-top: 6px;
}
.warntitle { color: #ffcf8a; font-size: 11px; font-weight: bold; }
.warntext { color: #c9a978; font-size: 10px; margin-top: 2px; line-height: 14px; width: 100%; }
.presetrow { flex-direction: row; align-items: center; margin-top: 7px; }
.preset {
  background-color: #1a1d22; border-radius: 7px; padding: 7px 11px; margin-right: 6px;
  border-width: 1px; border-color: #24272e;
}
.presettext { color: #d7dde6; font-size: 11px; }
.custominput {
  width: 88px; height: 30px; background-color: #0e1014; border-radius: 7px;
  border-width: 1px; border-color: #24272e; margin-right: 6px; padding-left: 7px;
  justify-content: center;
}
.customtext { color: #f2f4f8; font-size: 11px; }
.dim { color: #5b6470; }
.grant { margin-left: 0; }
.remainbox { margin-top: 7px; }
.remain { color: #ffb020; font-size: 12px; }
.progress { height: 5px; background-color: #0e1014; border-radius: 3px; margin-top: 5px; }
.progressfill { height: 5px; background-color: #35c46b; border-radius: 3px; }
.revokebtn { margin-top: 7px; align-self: flex-start; }
.footbar {
  width: 100%; height: 24px; background-color: #101216; align-items: center;
  justify-content: center; padding-left: 10px; padding-right: 10px;
}
.foottext { color: #6b7480; font-size: 10px; }
</style>
