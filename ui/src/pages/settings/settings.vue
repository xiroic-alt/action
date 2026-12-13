<template>
  <div class="pg">
    <div class="bar">
      <text class="title">设置</text>
      <div class="btn" @click="goBack"><text class="btntext">返回</text></div>
    </div>

    <scroller class="body">
      <div class="sec">
        <text class="label">服务器</text>
        <text class="row">已内置：{{ serverUrl }}</text>
        <text class="hint">地址随包固定，无需也不需要在这里填写。</text>
      </div>

      <div class="sec">
        <text class="label">本机状态</text>
        <text class="row">型号：{{ info.model || '未知' }}</text>
        <text class="row">系统：{{ info.os || '未知' }}</text>
        <text class="row">控制码：{{ code || '未登记' }}</text>
        <text class="row">设备 id：{{ deviceId || '-' }}</text>
        <text class="row">原生插件：{{ nativeOk ? '已加载' : '未加载（' + nativeMsg + '）' }} · 导出类型 {{ nativeTypeText }}</text>
        <text class="row">数据目录：{{ dataDir }}</text>
      </div>

      <div class="sec">
        <text class="label">授权与安全</text>
        <text class="hint">授权窗口只在首页设置；App 切后台仍会继续接受命令，直到到期或你点「立即收回」。重置登记会换一个新的控制码。</text>
        <div class="btn btndanger" @click="resetDevice"><text class="btntext btntextwhite">重置登记</text></div>
      </div>
    </scroller>

    <div class="footbar"><text class="foottext">{{ status }}</text></div>
  </div>
</template>

<script>
import { init, binding, unbind, nativeReady, nativeError, nativeType, DEFAULT_BASE_URL, dataDir } from '../../services/bridge.js'

export default {
  name: 'settings',
  data() {
    return {
      bound: false,
      deviceId: '',
      code: '',
      info: {},
      nativeOk: false,
      nativeMsg: '',
      nativeTypeText: '',
      dataDir: '',
      serverUrl: DEFAULT_BASE_URL,
      status: '本机状态'
    }
  },
  /* 这台固件上 onShow 不一定回调，created 一定跑 */
  created() {
    const self = this
    setTimeout(function () { self.load() }, 0)
  },
  onShow() {
    this.load()
  },
  methods: {
    load() {
      this.dataDir = dataDir() || '(未提供)'
      this.nativeOk = nativeReady()
      this.nativeMsg = nativeError()
      this.nativeTypeText = nativeType()
      if (!this.nativeOk) return
      const self = this
      init()
        .then(function () { return binding() })
        .then(function (b) {
          self.bound = Boolean(b && b.bound)
          self.deviceId = (b && b.deviceId) || ''
          self.code = (b && b.code) || ''
          self.info = b || {}
        })
        .catch(function (e) { self.status = '读取失败：' + errText(e) })
    },
    resetDevice() {
      const self = this
      unbind()
        .then(function () {
          self.bound = false
          self.deviceId = ''
          self.code = ''
          self.status = '已重置，回首页会自动重新登记'
        })
        .catch(function (e) { self.status = '重置失败：' + errText(e) })
    },
    goBack() {
      this.$page.finish()
    }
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
.title { color: #f2f4f8; font-size: 16px; font-weight: bold; }
.btn {
  background-color: #1a1d22; border-radius: 8px; padding: 8px 14px;
  border-width: 1px; border-color: #24272e;
}
.btnprimary { background-color: #4c9aff; border-color: #4c9aff; margin-top: 8px; }
.btndanger { background-color: #e5484d; border-color: #e5484d; margin-top: 8px; }
.btntext { color: #d7dde6; font-size: 13px; }
.btntextwhite { color: #06121f; font-weight: bold; }
.body { flex-grow: 1; padding: 12px; }
.sec {
  background-color: #14161a; border-radius: 10px; padding: 12px; margin-bottom: 10px;
  border-width: 1px; border-color: #24272e;
}
.label { color: #f2f4f8; font-size: 14px; font-weight: bold; margin-bottom: 6px; }
.fieldvalue { color: #f2f4f8; font-size: 13px; }
.dim { color: #5b6470; }
.field {
  height: 36px; background-color: #0e1014; color: #f2f4f8; border-radius: 8px;
  border-width: 1px; border-color: #24272e; font-size: 13px; padding-left: 8px;
}
.hint { color: #6b7480; font-size: 12px; margin-top: 6px; line-height: 17px; }
.row { color: #9aa4b2; font-size: 12px; margin-top: 4px; }
.footbar {
  width: 100%; min-height: 26px; background-color: #101216; align-items: center;
  justify-content: center; padding-left: 12px;
}
.foottext { color: #6b7480; font-size: 11px; }
</style>
