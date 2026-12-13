<template>
  <div class="pg">
    <div class="bar">
      <text class="title">设置</text>
      <div class="btn" @click="goBack"><text class="btntext">返回</text></div>
    </div>

    <scroller class="body">
      <div class="sec">
        <text class="label">服务器地址</text>
        <input class="field" type="text" placeholder="https://your-domain/penagent" :value="baseUrl" @input="onBaseInput" />
        <text class="hint">必须是 HTTPS 公网地址；控制台与设备走同一地址。保存后回首页点「获取控制码」。</text>
        <div class="btn primary" @click="save"><text class="btntext white">保存地址</text></div>
      </div>

      <div class="sec">
        <text class="label">本机状态</text>
        <text class="row">型号：{{ info.model || '未知' }}</text>
        <text class="row">系统：{{ info.os || '未知' }}</text>
        <text class="row">绑定：{{ bound ? deviceId : '未绑定' }}</text>
        <text class="row">原生插件：{{ nativeOk ? '已加载' : '未加载（' + nativeMsg + '）' }}</text>
      </div>

      <div class="sec">
        <text class="label">授权与安全</text>
        <text class="hint">授权窗口只在首页设置；切到后台会自动收回授权。解除绑定后设备需要重新配对。</text>
        <div class="btn danger" @click="unbindDevice"><text class="btntext white">解除绑定</text></div>
      </div>
    </scroller>

    <div class="footbar"><text class="foottext">{{ status }}</text></div>
  </div>
</template>

<script>
import { BasePage } from '../../base-page.js'
import { init, binding, saveBinding, unbind, nativeReady, nativeError } from '../../services/bridge.js'

export default {
  name: 'settings',
  extends: BasePage,
  data() {
    return {
      baseUrl: '',
      bound: false,
      deviceId: '',
      info: {},
      nativeOk: false,
      nativeMsg: '',
      status: '修改后记得保存'
    }
  },
  onShow() {
    this.nativeOk = nativeReady()
    this.nativeMsg = nativeError()
    if (!this.nativeOk) return
    init()
      .then(() => binding())
      .then((b) => {
        this.baseUrl = b.baseUrl || ''
        this.bound = Boolean(b.bound)
        this.deviceId = b.deviceId || ''
        this.info = b
      })
      .catch((e) => { this.status = '读取失败：' + errText(e) })
  },
  methods: {
    onBaseInput(e) {
      this.baseUrl = (e && e.target && e.target.value) || ''
    },
    save() {
      const url = String(this.baseUrl || '').trim()
      if (!/^https?:\/\//.test(url)) {
        this.status = '地址要以 http:// 或 https:// 开头'
        return
      }
      saveBinding({ baseUrl: url })
        .then(() => { this.status = '已保存，回首页点「获取控制码」' })
        .catch((e) => { this.status = '保存失败：' + errText(e) })
    },
    unbindDevice() {
      unbind()
        .then(() => {
          this.bound = false
          this.deviceId = ''
          this.status = '已解除绑定'
        })
        .catch((e) => { this.status = '解绑失败：' + errText(e) })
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
.btn.primary { background-color: #4c9aff; border-color: #4c9aff; margin-top: 8px; }
.btn.danger { background-color: #e5484d; border-color: #e5484d; margin-top: 8px; }
.btntext { color: #d7dde6; font-size: 13px; }
.btntext.white { color: #06121f; font-weight: bold; }
.body { flex-grow: 1; padding: 12px; }
.sec {
  background-color: #14161a; border-radius: 10px; padding: 12px; margin-bottom: 10px;
  border-width: 1px; border-color: #24272e;
}
.label { color: #f2f4f8; font-size: 14px; font-weight: bold; margin-bottom: 6px; }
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
