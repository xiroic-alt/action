<template>
  <div class="page">
    <div class="bar">
      <text class="title">Agent</text>
      <text class="status" :style="{ color: statusColor }">{{ status }}</text>
      <text class="model">cfg={{ cfgState }} len={{ visibleText.length }}</text>
      <div class="spacer"></div>
      <div class="btn btnSmall" @click="openMore"><text class="btn-text">更多</text></div>
      <div class="btn btnSmall" @click="openSettings"><text class="btn-text">设置</text></div>
    </div>

    <div class="body">
      <div v-if="settings">
        <text class="label">网关地址（点按编辑）</text>
        <div class="field" @click="editUrl"><text class="valText">{{ form.url || 'http://IP:端口' }}</text></div>
        <text class="label">访问令牌（点按编辑）</text>
        <div class="field" @click="editToken"><text class="valText">{{ form.token ? form.token.slice(0, 12) + '…' : 'Bearer token' }}</text></div>
        <div class="row">
          <div class="btn btnSmall" @click="cycleModel"><text class="btn-text">模型</text></div>
          <text class="val">{{ form.model || '默认' }}</text>
          <div class="btn btnSmall" @click="cyclePermission"><text class="btn-text">权限</text></div>
          <text class="val">{{ form.permission }}</text>
        </div>
        <div class="row">
          <div class="btn btnSmall" @click="applySettings"><text class="btn-text">保存</text></div>
          <div class="btn btnSmall" @click="settings = false"><text class="btn-text">返回</text></div>
          <div class="btn btnSmall" @click="loadWorkspace('')"><text class="btn-text">工作区</text></div>
        </div>
      </div>

      <div v-if="panel === 'tasks'">
        <div class="row">
          <text class="label">最近任务</text>
          <div class="btn btnSmall" @click="loadTasks"><text class="btn-text">刷新</text></div>
          <div class="btn btnSmall" @click="panel = ''"><text class="btn-text">返回</text></div>
        </div>
        <text v-for="(t, i) in tasks" :key="i" class="line" @click="showTask(t)">{{ t.status }} · {{ t.task }}</text>
        <text v-if="!tasks.length" class="hint">暂无任务</text>
      </div>

      <div v-if="panel === 'files'">
        <div class="row">
          <text class="label">工作区 /{{ wsPath }}</text>
          <div class="btn btnSmall" @click="wsUp"><text class="btn-text">上级</text></div>
          <div class="btn btnSmall" @click="panel = ''"><text class="btn-text">返回</text></div>
        </div>
        <text v-for="(e, i) in wsEntries" :key="i" class="line" @click="openEntry(e)">{{ e.dir ? '[目录] ' : '' }}{{ e.name }}{{ e.dir ? '' : ' ' + e.size + 'B' }}</text>
      </div>

      <div v-if="panel === 'file'">
        <div class="row">
          <text class="label">{{ filePath }}</text>
          <div class="btn btnSmall" @click="panel = 'files'"><text class="btn-text">返回</text></div>
        </div>
        <text class="line">{{ fileText }}</text>
      </div>

      <scroller v-if="!settings && !panel" class="out" scroll-direction="vertical">
        <text class="hint">{{ hint }}</text>
        <text class="line">{{ visibleText }}</text>
      </scroller>
    </div>

    <div v-if="!settings && !panel" class="foot">
      <div class="input" @click="editTask"><text class="valText">{{ task || '点这里输入任务…' }}</text></div>
      <div v-if="busy" class="btn btnDanger" @click="stop"><text class="btn-text">停止</text></div>
      <div v-if="!busy" class="btn btnPrimary" @click="send"><text class="btn-text">发送</text></div>
    </div>
  </div>
</template>

<script>
import { loadCfg, saveCfg } from '../../services/cfg.js'
import { createIME } from '../../services/ime.js'
import { startTask, pollTask, stopTask, listModels, listTasks, listWorkspace, readFile } from '../../services/agent.js'

export default {
  data() {
    return {
      settings: false,
      busy: false,
      task: '',
      status: '就绪',
      hint: '点右上角「设置」填网关与令牌，然后输入任务发送',
      form: { url: '', token: '', model: '', permission: 'auto' },
      cfg: { url: '', token: '', timeout: 600 },
      cfgState: 'no',
      models: [],
      modelIndex: -1,
      permissions: ['auto', 'accept-edits', 'plan', 'ask'],
      permissionIndex: 0,
      taskId: '',
      seq: 0,
      tools: [],
      answer: '',
      visibleText: '',
      resume: '',
      lastSession: '',
      timer: null,
      usage: '',
      panel: '',
      tasks: [],
      wsPath: '',
      wsEntries: [],
      filePath: '',
      fileText: '',
      currentTaskLabel: '',
      ime: null
    }
  },
  computed: {
    statusColor() {
      if (this.busy) return '#8ab4f8'
      if (this.status === '就绪' || this.status === '已保存') return '#9aa0a6'
      return this.status.indexOf('失败') === 0 ? '#f28b82' : '#81c995'
    }
  },
  onShow() {
    // 每次页面显示都重读配置；cfg 里带 smoke 且还没跑过时自动发一条
    this.cfg = loadCfg()
    this.cfgState = this.cfg && this.cfg.token ? 'ok' : 'empty'
    if (this.cfg.smoke && !this.busy && !this.visibleText) {
      this.task = String(this.cfg.smoke)
      setTimeout(() => this.send(), 800)
    }
  },
  created() {
    try {
      this.ime = createIME()
    } catch (e) {
      this.ime = null
    }
    this.cfg = loadCfg()
    this.cfgState = this.cfg && this.cfg.token ? 'ok' : 'empty'
    this.form.url = this.cfg.url
    this.form.token = this.cfg.token
    this.form.model = this.cfg.model || ''
    this.form.permission = this.cfg.permission || 'auto'
    this.lastSession = this.cfg.lastSession || ''
    if (!this.cfg.token) this.settings = true
    this.refreshModels()
    if (this.cfg.smoke) {
      this.task = String(this.cfg.smoke)
      setTimeout(() => this.send(), 1200)
    }
  },
  methods: {
    async refreshModels() {
      try {
        const data = await listModels(this.cfg)
        this.models = (data.models || []).slice(0, 8)
      } catch (e) {
        this.models = []
      }
    },
    openMore() {
      this.panel = 'tasks'
      this.loadTasks()
    },
    async loadTasks() {
      try {
        const data = await listTasks(this.cfg)
        this.tasks = (data.tasks || []).slice(0, 12)
      } catch (e) {
        this.status = '任务列表失败'
      }
    },
    showTask(t) {
      this.task = t.task
      this.panel = ''
      this.answer = t.text || ''
      this.setText('任务 ' + t.id + '（' + t.status + '）')
    },
    async loadWorkspace(rel) {
      try {
        const data = await listWorkspace(this.cfg, rel)
        this.wsPath = data.path === '.' ? '' : (data.path || '')
        this.wsEntries = (data.entries || []).slice(0, 100)
        this.panel = 'files'
      } catch (e) {
        this.status = '读取工作区失败'
      }
    },
    openEntry(e) {
      const rel = (this.wsPath ? this.wsPath + '/' : '') + e.name
      if (e.dir) this.loadWorkspace(rel)
      else this.openFile(rel)
    },
    async openFile(rel) {
      try {
        const data = await readFile(this.cfg, rel)
        this.filePath = rel
        this.fileText = data.text || ''
        this.panel = 'file'
      } catch (e) {
        this.status = '读取文件失败'
      }
    },
    wsUp() {
      const parts = this.wsPath.split('/').filter((x) => x)
      parts.pop()
      this.loadWorkspace(parts.join('/') || '.')
    },
    async editTask() {
      if (!this.ime) {
        this.status = '无输入法'
        return
      }
      try {
        const text = await this.ime.open({ text: this.task, placeholder: '输入任务', maxlength: 2000 })
        if (text !== null && text !== undefined) this.task = text
      } catch (e) {
        this.status = '输入失败'
      }
    },
    async editUrl() {
      if (!this.ime) return
      try {
        const text = await this.ime.open({ text: this.form.url, placeholder: '网关地址', maxlength: 200 })
        if (text !== null && text !== undefined) this.form.url = text
      } catch (e) {}
    },
    async editToken() {
      if (!this.ime) return
      try {
        const text = await this.ime.open({ text: '', placeholder: '粘贴或输入令牌', maxlength: 200 })
        if (text !== null && text !== undefined && text) this.form.token = text
      } catch (e) {}
    },
    openSettings() {
      this.form.url = this.cfg.url
      this.form.token = this.cfg.token
      this.form.model = this.cfg.model || ''
      this.settings = true
    },
    cycleModel() {
      if (!this.models.length) return
      this.modelIndex = (this.modelIndex + 1) % (this.models.length + 1)
      this.form.model = this.modelIndex === this.models.length ? '' : this.models[this.modelIndex]
    },
    cyclePermission() {
      this.permissionIndex = (this.permissionIndex + 1) % this.permissions.length
      this.form.permission = this.permissions[this.permissionIndex]
    },
    applySettings() {
      const saved = saveCfg({
        url: this.form.url, token: this.form.token, model: this.form.model,
        permission: this.form.permission, timeout: this.cfg.timeout, lastSession: this.lastSession
      })
      if (!saved) {
        this.status = '保存失败'
        return
      }
      this.cfg = saved
      this.cfgState = 'ok'
      this.settings = false
      this.status = '已保存'
      this.refreshModels()
    },
    plain(text) {
      return String(text || '')
        .replace(/```[a-zA-Z]*\n?/g, '')
        .replace(/\*\*([^*]+)\*\*/g, '$1')
        .replace(/`([^`]+)`/g, '$1')
    },
    setText(prefix) {
      const head = prefix ? prefix + '\n' : ''
      const tools = this.tools.length ? '工具：' + this.tools.join(', ') + '\n\n' : ''
      const usage = this.usage ? '\n\n' + this.usage : ''
      this.visibleText = head + tools + this.plain(this.answer) + usage
    },
    send() {
      const task = String(this.task || '').trim()
      if (!task || this.busy) return
      this.busy = true
      this.status = '运行中'
      this.task = ''
      this.tools = []
      this.answer = ''
      this.seq = 0
      this.usage = ''
      this.currentTaskLabel = task
      this.setText('▶ ' + task)
      startTask(this.cfg, {
        task: task,
        model: this.cfg.model || '',
        permission: this.cfg.permission || 'auto',
        resume: this.resume && this.lastSession ? this.lastSession : ''
      }).then((id) => {
        this.taskId = id
        this.poll()
      }).catch((e) => {
        this.busy = false
        this.status = '失败'
        this.setText('错误：' + (e && e.message ? e.message : e))
      })
    },
    poll() {
      if (this.timer) clearTimeout(this.timer)
      this.timer = setTimeout(async () => {
        if (!this.busy || !this.taskId) return
        try {
          const st = await pollTask(this.cfg, this.taskId, this.seq)
          if (st.events && st.events.length) this.seq += st.events.length
          if (st.tools && st.tools.length) this.tools = st.tools
          if (st.text !== this.answer) {
            this.answer = st.text || ''
            this.setText('▶ ' + this.currentTaskLabel)
          }
          if (st.sessionId && st.sessionId !== this.lastSession) {
            this.lastSession = st.sessionId
            this.cfg.lastSession = st.sessionId
          }
          if (st.status === 'done' || st.status === 'failed') {
            this.busy = false
            this.status = st.status === 'done' ? '完成' : ('失败：' + st.exitCode)
            if (st.meta && st.meta.output_tokens) this.usage = st.meta.output_tokens + ' tokens'
            this.setText('▶ ' + this.currentTaskLabel)
            return
          }
          this.poll()
        } catch (e) {
          this.status = '轮询失败'
          this.poll()
        }
      }, 700)
    },
    stop() {
      if (this.taskId) stopTask(this.cfg, this.taskId)
      if (this.timer) clearTimeout(this.timer)
      this.timer = null
      this.busy = false
      this.status = '已停止'
    }
  }
}
</script>

<style>
.page { width: 960px; height: 266px; background-color: #101418; position: relative; }
.bar { position: absolute; left: 0; top: 0; width: 960px; flex-direction: row; align-items: center; height: 34px; padding-left: 12px; padding-right: 12px; }
.title { color: #e8eaed; font-size: 16px; font-weight: bold; margin-right: 8px; }
.status { font-size: 12px; margin-right: 8px; }
.model { font-size: 12px; color: #7f8896; }
.spacer { flex: 1; }
.body { position: absolute; left: 12px; top: 36px; width: 936px; height: 176px; }
.line { color: #dfe3e8; font-size: 14px; line-height: 20px; }
.hint { color: #79808a; font-size: 14px; }
.out { width: 936px; height: 176px; }
.foot { position: absolute; left: 0; top: 216px; width: 960px; flex-direction: row; align-items: center; height: 46px; padding-left: 10px; padding-right: 10px; }
.input { flex: 1; height: 30px; background-color: #1c2128; color: #e8eaed; font-size: 14px; padding-left: 10px; padding-right: 10px; margin-right: 6px; border-radius: 6px; }
.btn { height: 30px; padding-left: 12px; padding-right: 12px; margin-left: 6px; border-radius: 6px; background-color: #2a3039; justify-content: center; align-items: center; }
.btnSmall { height: 26px; padding-left: 10px; padding-right: 10px; }
.btnPrimary { background-color: #2d5f4b; }
.btnDanger { background-color: #5f2d2d; }
.btn-text { color: #e8eaed; font-size: 13px; }
.label { color: #9aa0a6; font-size: 12px; margin-top: 4px; }
.field { height: 28px; background-color: #1c2128; color: #e8eaed; font-size: 13px; padding-left: 10px; margin-top: 2px; border-radius: 6px; }
.row { flex-direction: row; align-items: center; margin-top: 6px; }
.val { color: #c7cdd6; font-size: 12px; margin-left: 6px; margin-right: 10px; }
.valText { color: #e8eaed; font-size: 13px; }
</style>
