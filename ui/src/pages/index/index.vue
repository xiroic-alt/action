<template>
  <div class="page">
    <div class="topline">
      <text class="title">Agent v{{ appVer }}</text>
      <text class="status" :style="{ color: statusColor }">{{ status }}</text>
    </div>
    <div class="bar">
      <div class="chip" @click="panel = 'model'"><text class="chipText">{{ modelLabel }}</text></div>
      <div class="chip" @click="panel = 'permission'"><text class="chipText">{{ cfg.permission }}</text></div>
      <div class="chip" @click="cycleReasoning"><text class="chipText">思:{{ cfg.reasoning || 'auto' }}</text></div>
      <div class="chip" @click="panel = 'pen'"><text class="chipText">笔:{{ penLabel }}</text></div>
      <div class="spacer"></div>
      <div class="btn btnSmall" @click="openMore"><text class="btn-text">会话</text></div>
      <div class="btn btnSmall" @click="openSettings"><text class="btn-text">设置</text></div>
    </div>

    <div class="body">
      <!-- 模型选择 -->
      <div v-if="panel === 'model'">
        <div class="row"><text class="label">选择模型</text><div class="btn btnSmall" @click="addModel"><text class="btn-text">添加</text></div><div class="btn btnSmall" @click="panel = ''"><text class="btn-text">返回</text></div></div>
        <text class="line" @click="pickModel('')">{{ cfg.model ? '' : '✓ ' }}默认（{{ defaultModel || '网关配置' }}）</text>
        <text v-for="(m, i) in allModels" :key="i" class="line" @click="pickModel(m)">{{ cfg.model === m ? '✓ ' : '' }}{{ m }}</text>
      </div>

      <!-- 权限模式 -->
      <div v-if="panel === 'permission'">
        <div class="row"><text class="label">Agent 权限模式</text><div class="btn btnSmall" @click="panel = ''"><text class="btn-text">返回</text></div></div>
        <text v-for="(pm, i) in permissions" :key="i" class="line" @click="pickPermission(pm)">{{ cfg.permission === pm ? '✓ ' : '' }}{{ pm }}{{ pm === 'plan' ? '（只读计划）' : '' }}{{ pm === 'accept-edits' ? '（自动接受编辑）' : '' }}</text>
      </div>

      <!-- 笔端执行授权 -->
      <div v-if="panel === 'pen'">
        <div class="row"><text class="label">笔上执行权限</text><div class="btn btnSmall" @click="panel = ''"><text class="btn-text">返回</text></div></div>
        <text class="line" @click="pickPen('off')">{{ penMode === 'off' ? '✓ ' : '' }}关闭（Agent 不能在笔上执行）</text>
        <text class="line" @click="pickPen('auto')">{{ penMode === 'auto' ? '✓ ' : '' }}自动执行</text>
        <text class="line" @click="pickPen('review')">{{ penMode === 'review' ? '✓ ' : '' }}审核（每条确认）</text>
        <text class="hint">命令以 root 运行，请只在你信任的任务里开启。</text>
      </div>

      <!-- 待审核命令 -->
      <div v-if="panel === 'review'">
        <text class="label">笔上待执行命令</text>
        <text class="line">{{ pendingCmd }}</text>
        <div class="row">
          <div class="btn btnPrimary" @click="approveCmd"><text class="btn-text">允许</text></div>
          <div class="btn btnDanger" @click="rejectCmd"><text class="btn-text">拒绝</text></div>
        </div>
      </div>

      <!-- 任务历史：显示发送内容 -->
      <div v-if="panel === 'tasks'">
        <div class="row"><text class="label">历史（{{ taskFilterLabel }}）</text>
          <div class="btn btnSmall" @click="cycleFilter"><text class="btn-text">筛选</text></div>
          <div class="btn btnSmall" @click="loadPenLog"><text class="btn-text">执行记录</text></div>
          <div class="btn btnSmall" @click="loadTasks"><text class="btn-text">刷新</text></div>
          <div class="btn btnSmall" @click="panel = ''"><text class="btn-text">返回</text></div></div>
        <scroller class="out" scroll-direction="vertical">
          <text v-for="(t, i) in tasks" :key="i" class="line" @click="openTask(t)">{{ t.archive ? '［归档］' : '' }}{{ clock(t.startedAt) }} · {{ t.status === 'running' ? '运行中' : (t.status === 'done' ? '完成' : '失败') }} · {{ t.task }}</text>
          <text v-if="!tasks.length" class="hint">暂无记录</text>
        </scroller>
      </div>

      <!-- 单条记录详情：完整问答 + 续聊 -->
      <div v-if="panel === 'detail'">
        <div class="row"><text class="label">{{ clock(detail.startedAt) }} · {{ detail.status }}</text><div class="spacer"></div>
          <div class="btn btnSmall btnPrimary" @click="continueTask"><text class="btn-text">继续这条</text></div>
          <div class="btn btnSmall" @click="toggleArchive"><text class="btn-text">{{ detail.archive ? '取消归档' : '归档' }}</text></div>
          <div class="btn btnSmall btnDanger" @click="removeTask"><text class="btn-text">删除</text></div>
          <div class="btn btnSmall" @click="panel = 'tasks'"><text class="btn-text">返回</text></div></div>
        <scroller class="out" scroll-direction="vertical">
          <text class="you">你：{{ detail.task }}</text>
          <div v-for="(m, i) in detail.timeline || []" :key="i">
            <text v-if="m.kind === 'thinking'" class="think" @click="toggleDetail(i)">{{ m._open ? m.text : '💭 思考 ' + (m.text || '').length + ' 字（点开）' }}</text>
            <text v-else-if="m.kind === 'tool_use'" class="tool" @click="toggleDetail(i)">{{ m._open ? '⚙ ' + m.name + '  ' + m.input : '⚙ ' + m.name + ' ' + firstLine(m.input) + ' ▸' }}</text>
            <text v-else-if="m.kind === 'tool_result'" class="toolout" @click="toggleDetail(i)">{{ m._open ? m.out : '↳ ' + firstLine(m.out) + ' …' }}</text>
            <text v-else class="line">{{ m.text }}</text>
          </div>
          <text v-if="!(detail.timeline || []).length" class="line">{{ detail.text || '（无回复）' }}</text>
          <text class="meta">{{ detail.model || '' }} · {{ detail.tokens || 0 }} tokens · {{ detail.workspace || '' }}</text>
        </scroller>
      </div>

      <!-- 笔上执行记录 -->
      <div v-if="panel === 'penlog'">
        <div class="row"><text class="label">笔上执行记录</text><div class="btn btnSmall" @click="loadPenLog"><text class="btn-text">刷新</text></div><div class="btn btnSmall" @click="panel = ''"><text class="btn-text">返回</text></div></div>
        <scroller class="out" scroll-direction="vertical">
          <div v-for="(h, i) in penLog" :key="i">
            <text class="you">{{ clock(h.at) }} · $ {{ h.cmd }}</text>
            <text class="line">{{ (h.out || '').slice(0, 200) }}</text>
          </div>
          <text v-if="!penLog.length" class="hint">暂无执行记录</text>
        </scroller>
      </div>

      <!-- 会话列表 -->
      <div v-if="panel === 'sessions'">
        <div class="row"><text class="label">会话</text>
          <div class="btn btnSmall" @click="loadSessions"><text class="btn-text">刷新</text></div>
          <div class="btn btnSmall" @click="panel = 'tasks'; loadTasks()"><text class="btn-text">全部记录</text></div>
          <div class="btn btnSmall" @click="panel = 'workspaces'; loadWorkspaces()"><text class="btn-text">工作区</text></div>
          <div class="btn btnSmall" @click="panel = ''"><text class="btn-text">返回</text></div></div>
        <scroller class="out" scroll-direction="vertical">
          <text v-for="(s, i) in sessions" :key="i" class="line" @click="pickSession(s)">{{ clock(s.updatedAt) }} · {{ s.count }} 条 · {{ s.preview }}</text>
          <text v-if="!sessions.length" class="hint">暂无会话</text>
        </scroller>
      </div>

      <!-- 工作区 -->
      <div v-if="panel === 'workspaces'">
        <div class="row"><text class="label">工作区</text><div class="btn btnSmall" @click="addWorkspace"><text class="btn-text">新建</text></div><div class="btn btnSmall" @click="panel = ''"><text class="btn-text">返回</text></div></div>
        <text v-for="(w, i) in workspaces" :key="i" class="line" @click="pickWorkspace(w)">{{ cfg.workspace === w.name ? '✓ ' : '' }}{{ w.name }}（{{ w.files }} 项）</text>
      </div>

      <!-- 工作区文件 -->
      <div v-if="panel === 'files'">
        <div class="row"><text class="label">/{{ cfg.workspace }}/{{ wsPath }}</text><div class="btn btnSmall" @click="wsUp"><text class="btn-text">上级</text></div><div class="btn btnSmall" @click="panel = ''"><text class="btn-text">返回</text></div></div>
        <text v-for="(e, i) in wsEntries" :key="i" class="line" @click="openEntry(e)">{{ e.dir ? '[目录] ' : '' }}{{ e.name }}{{ e.dir ? '' : ' ' + e.size + 'B' }}</text>
      </div>

      <div v-if="panel === 'file'">
        <div class="row"><text class="label">{{ filePath }}</text><div class="btn btnSmall" @click="panel = 'files'"><text class="btn-text">返回</text></div></div>
        <scroller class="out" scroll-direction="vertical"><text class="line">{{ fileText }}</text></scroller>
      </div>

      <!-- 设置 -->
      <div v-if="panel === 'settings'">
        <div class="row"><text class="label">网关</text><div class="btn btnSmall" @click="editUrl"><text class="btn-text">{{ form.url }}</text></div></div>
        <div class="row"><text class="label">令牌</text><div class="btn btnSmall" @click="editToken"><text class="btn-text">{{ form.token ? form.token.slice(0, 10) + '…' : '未设置' }}</text></div></div>
        <div class="row"><div class="btn btnPrimary" @click="applySettings"><text class="btn-text">保存</text></div><div class="btn btnSmall" @click="panel = ''"><text class="btn-text">返回</text></div></div>
      </div>

      <!-- 主输出 -->
      <scroller v-if="!panel" class="out" scroll-direction="vertical">
        <div v-if="!timeline.length">
          <text class="hint">{{ hint }}</text>
          <div class="row">
            <div class="quick" @click="quick('列出工作区文件')"><text class="btn-text">列工作区</text></div>
            <div class="quick" @click="quick('用 penexec 查看笔的磁盘占用')"><text class="btn-text">笔磁盘</text></div>
            <div class="quick" @click="quick('读取 note.txt 并总结')"><text class="btn-text">读文件</text></div>
          </div>
        </div>
        <div v-for="(m, i) in timeline" :key="i">
          <text v-if="m.kind === 'user'" class="you">你：{{ m.text }}</text>
          <text v-else-if="m.kind === 'thinking'" class="think" @click="toggleItem(i, timeline)">{{ m._open ? m.text : '💭 思考 ' + (m.text || '').length + ' 字（点开）' }}</text>
          <text v-else-if="m.kind === 'tool_use'" class="tool" @click="toggleItem(i, timeline)">{{ m._open ? '⚙ ' + m.name + '  ' + m.input : '⚙ ' + m.name + ' ' + firstLine(m.input) + ' ▸' }}</text>
          <text v-else-if="m.kind === 'tool_result'" class="toolout" @click="toggleItem(i, timeline)">{{ m._open ? m.out : '↳ ' + firstLine(m.out) + ' …' }}</text>
          <text v-else class="line">{{ m.text }}</text>
        </div>
        <text v-if="sessionLabel" class="meta">{{ sessionLabel }}</text>
      </scroller>
    </div>

    <div v-if="!panel" class="foot">
      <div class="input" @click="editTask"><text class="valText">{{ task || '点这里输入任务…' }}</text></div>
      <div v-if="busy" class="btn btnDanger" @click="stop"><text class="btn-text">停止</text></div>
      <div v-if="!busy && lastTask" class="btn btnSmall" @click="retry"><text class="btn-text">重试</text></div>
      <div v-if="!busy" class="btn btnSmall" @click="newSession"><text class="btn-text">新会话</text></div>
      <div v-if="!busy" class="btn btnPrimary" @click="send"><text class="btn-text">发送</text></div>
    </div>
  </div>
</template>

<script>
import { loadCfg, saveCfg } from '../../services/cfg.js'
import { createIME } from '../../services/ime.js'
import {
  startTask, pollTask, stopTask, listModels, listTasks,
  listWorkspaces, createWorkspace, listWorkspace, readFile,
  setPenMode, penPoll, penResult, penHistory, clearTasks, archiveTask, deleteTask, listSessions
} from '../../services/agent.js'

export default {
  data() {
    return {
      appVer: '0.6.8',
      panel: '',
      busy: false,
      task: '',
      status: '就绪',
      hint: '点右上角「设置」填网关与令牌；顶部可切换模型、权限与笔上执行授权',
      form: { url: '', token: '' },
      cfg: { url: '', token: '', model: '', permission: 'auto', reasoning: 'auto', workspace: 'agent-ws', customModels: [] },
      cfgOk: false,
      models: [],
      defaultModel: '',
      permissions: ['auto', 'accept-edits', 'plan', 'ask'],
      workspaces: [],
      tasks: [],
      wsPath: '',
      wsEntries: [],
      filePath: '',
      fileText: '',
      taskId: '',
      seq: 0,
      tools: [],
      answer: '',
      visibleText: '',
      history: [],
      detail: {},
      lastTask: '',
      sessionLabel: '',
      penLog: [],
      sessions: [],
      timeline: [],
      taskFilter: '0',
      usage: '',
      currentTaskLabel: '',
      timer: null,
      ime: null,
      penMode: 'off',
      penTimer: null,
      awakeTimer: null,
      pendingCmd: '',
      pendingId: ''
    }
  },
  computed: {
    statusColor() {
      if (this.busy) return '#8ab4f8'
      if (this.status === '就绪' || this.status === '已保存') return '#9aa0a6'
      return this.status.indexOf('失败') === 0 ? '#f28b82' : '#81c995'
    },
    modelLabel() {
      const name = this.cfg.model || this.defaultModel || ''
      if (!name) return '未取到默认模型'
      const tail = name.length > 22 ? name.slice(-22) : name
      return this.cfg.model ? tail : ('默认·' + tail)
    },
    allModels() {
      const list = this.models.slice()
      ;(this.cfg.customModels || []).forEach((m) => { if (list.indexOf(m) < 0) list.push(m) })
      return list
    },
    taskFilterLabel() {
      return this.taskFilter === 'all' ? '全部' : this.taskFilter === '1' ? '已归档' : '未归档'
    },
    penLabel() {
      return this.penMode === 'off' ? '关' : this.penMode === 'auto' ? '自动' : '审核'
    }
  },
  created() {
    try { this.ime = createIME() } catch (e) { this.ime = null }
    this.reload()
  },
  onShow() {
    this.reload()
  },
  methods: {
    reload() {
      this.cfg = loadCfg()
      this.cfgOk = !!(this.cfg.token)
      this.form.url = this.cfg.url
      this.form.token = this.cfg.token
      if (!this.cfgOk) this.panel = 'settings'
      this.refreshModels()
      this.resumeRunning()
      this.restoreSession()
      this.startPenPoll()
      this.startKeepAwake()
    },
    startKeepAwake() {
      if (this.awakeTimer) clearInterval(this.awakeTimer)
      // 必须异步：同步 exec 遇到 hal-screen 偶发不返回会把 QuickJS 主线程永久冻死
      const tick = () => {
        try { bilinet.execAsync('/bin/timeout 3 /bin/hal-screen keep') } catch (e) {}
      }
      tick()
      this.awakeTimer = setInterval(tick, 20000)
    },
    async refreshModels() {
      try {
        const data = await listModels(this.cfg)
        this.models = (data.models || []).slice(0, 20)
        this.defaultModel = data.defaultModel || ''
      } catch (e) { this.models = [] }
    },
    async restoreSession() {
      if (!this.cfgOk || !this.cfg.lastSession || this.timeline.length) return
      try {
        const data = await listTasks(this.cfg, 'all')
        const mine = (data.tasks || [])
          .filter((t) => t.sessionId && t.sessionId === this.cfg.lastSession)
          .sort((a, b) => a.startedAt - b.startedAt)
        if (!mine.length) return
        const tl = []
        mine.forEach((t) => {
          tl.push({ kind: 'user', text: t.task })
          ;(t.timeline || []).forEach((x) => tl.push(x))
        })
        this.timeline = tl
        this.sessionLabel = '继续会话 ' + String(this.cfg.lastSession).slice(0, 8)
      } catch (e) {}
    },
    async resumeRunning() {
      try {
        const data = await listTasks(this.cfg, this.cfg.workspace)
        this.tasks = (data.tasks || []).slice(0, 12)
        const running = this.tasks.find((t) => t.status === 'running')
        if (running && !this.busy) {
          this.taskId = running.id
          this.currentTaskLabel = running.task
          this.busy = true
          this.status = '云端运行中'
          this.streaming = false
          this.pushMsg('user', running.task)
          this.setText()
          this.poll()
        }
      } catch (e) {}
    },
    openMore() {
      this.panel = 'sessions'
      this.loadSessions()
    },
    async loadSessions() {
      try {
        const data = await listSessions(this.cfg)
        this.sessions = data.sessions || []
      } catch (e) { this.sessions = [] }
    },
    pickSession(s) {
      if (s.sessionId) {
        this.cfg.lastSession = s.sessionId
        this.persist()
      }
      this.panel = 'tasks'
      this.loadTasks()
    },
    openSettings() { this.panel = 'settings' },
    quick(text) {
      this.task = text
      this.send()
    },
    cycleReasoning() {
      const list = ['auto', 'off', 'low', 'medium', 'high', 'max']
      const i = list.indexOf(this.cfg.reasoning || 'auto')
      this.cfg.reasoning = list[(i + 1) % list.length]
      this.persist()
    },
    cycleFilter() {
      const list = ['0', '1', 'all']
      const i = list.indexOf(this.taskFilter)
      this.taskFilter = list[(i + 1) % list.length]
      this.loadTasks()
    },
    async toggleArchive() {
      if (!this.detail || !this.detail.id) return
      try {
        await archiveTask(this.cfg, this.detail.id, !this.detail.archive)
        this.detail.archive = !this.detail.archive
        this.status = this.detail.archive ? '已归档' : '已取消归档'
        this.loadTasks()
      } catch (e) { this.status = '归档失败' }
    },
    async removeTask() {
      if (!this.detail || !this.detail.id) return
      try {
        await deleteTask(this.cfg, this.detail.id)
        this.status = '已删除'
        this.panel = 'tasks'
        this.loadTasks()
      } catch (e) { this.status = '删除失败' }
    },
    async loadPenLog() {
      try {
        const data = await penHistory(this.cfg)
        this.penLog = data.history || []
        this.panel = 'penlog'
      } catch (e) { this.status = '读取执行记录失败' }
    },
    async doClearTasks() {
      await clearTasks(this.cfg)
      this.tasks = []
      this.status = '历史已清空'
    },
    async loadTasks() {
      try {
        const data = await listTasks(this.cfg, this.taskFilter)
        this.tasks = (data.tasks || []).slice(0, 50)
      } catch (e) { this.status = '任务列表失败' }
    },
    async loadWorkspaces() {
      try {
        const data = await listWorkspaces(this.cfg)
        this.workspaces = data.workspaces || []
      } catch (e) {}
    },
    clock(ms) {
      if (!ms) return ''
      const d = new Date(Number(ms))
      const p2 = (n) => (n < 10 ? '0' + n : '' + n)
      return p2(d.getMonth() + 1) + '-' + p2(d.getDate()) + ' ' + p2(d.getHours()) + ':' + p2(d.getMinutes())
    },
    openTask(t) {
      this.detail = t
      this.panel = 'detail'
      if (t.status === 'running' && !this.busy) {
        this.taskId = t.id
        this.currentTaskLabel = t.task
        this.busy = true
        this.poll()
      }
    },
    continueTask() {
      const d = this.detail || {}
      if (d.sessionId) {
        this.cfg.lastSession = d.sessionId
        this.persist()
        this.history = []
        if (d.task) this.pushMsg('user', d.task)
        if (d.text) this.pushMsg('agent', d.text)
        this.sessionLabel = '已续接会话 ' + String(d.sessionId).slice(0, 8)
        this.status = '已续接'
      } else {
        this.status = '该记录没有会话号'
      }
      this.panel = ''
    },
    newSession() {
      this.cfg.lastSession = ''
      this.persist()
      this.history = []
      this.sessionLabel = '新会话'
      this.answer = ''
      this.visibleText = ''
      this.status = '新会话'
    },
    retry() {
      if (!this.lastTask) return
      this.task = this.lastTask
      this.send()
    },
    firstLine(s) {
      const t = String(s || '').replace(/\s+/g, ' ').trim()
      return t.length > 60 ? t.slice(0, 60) : t
    },
    toggleItem(i, list) {
      const m = list[i]
      if (!m) return
      list[i] = Object.assign({}, m, { _open: !m._open })
    },
    toggleDetail(i) {
      const list = this.detail.timeline || []
      const m = list[i]
      if (!m) return
      list[i] = Object.assign({}, m, { _open: !m._open })
      this.detail = Object.assign({}, this.detail, { timeline: list })
    },
    pushMsg(role, text) {
      // 时间线：用户消息直接入列
      this.timeline.push({ kind: 'user', text: String(text || '') })
      if (this.timeline.length > 200) this.timeline.splice(0, this.timeline.length - 200)
    },
    applyTimeline(items) {
      // 服务端时间线替换（保留本地 user 条目）
      const users = this.timeline.filter((m) => m.kind === 'user')
      this.timeline = users.concat(items || [])
    },
    pickModel(m) {
      this.cfg.model = m
      this.persist()
      this.panel = ''
    },
    pickPermission(pm) {
      this.cfg.permission = pm
      this.persist()
      this.panel = ''
    },
    async addModel() {
      if (!this.ime) return
      const text = await this.ime.open({ text: '', placeholder: '模型 ID，如 deepseek-ai/deepseek-v4.1-flash', maxlength: 120 })
      if (!text) return
      const list = (this.cfg.customModels || []).slice()
      if (list.indexOf(text) < 0) list.push(text)
      this.cfg.customModels = list
      this.cfg.model = text
      this.persist()
      this.panel = ''
    },
    pickWorkspace(w) {
      this.cfg.workspace = w.name
      this.persist()
      this.panel = 'files'
      this.loadWorkspace('')
    },
    async addWorkspace() {
      if (!this.ime) return
      const name = await this.ime.open({ text: '', placeholder: '新工作区名称（字母数字）', maxlength: 40 })
      if (!name) return
      try {
        await createWorkspace(this.cfg, name)
        await this.loadWorkspaces()
      } catch (e) { this.status = '新建失败' }
    },
    async loadWorkspace(rel) {
      try {
        const data = await listWorkspace(this.cfg, this.cfg.workspace, rel)
        this.wsPath = data.path === '.' ? '' : (data.path || '')
        this.wsEntries = (data.entries || []).slice(0, 100)
        this.panel = 'files'
      } catch (e) { this.status = '读取工作区失败' }
    },
    openEntry(e) {
      const rel = (this.wsPath ? this.wsPath + '/' : '') + e.name
      if (e.dir) this.loadWorkspace(rel)
      else this.openFile(rel)
    },
    async openFile(rel) {
      try {
        const data = await readFile(this.cfg, this.cfg.workspace, rel)
        this.filePath = rel
        this.fileText = data.text || ''
        this.panel = 'file'
      } catch (e) { this.status = '读取文件失败' }
    },
    wsUp() {
      const parts = this.wsPath.split('/').filter((x) => x)
      parts.pop()
      this.loadWorkspace(parts.join('/') || '.')
    },
    persist() {
      const saved = saveCfg(this.cfg)
      if (saved) { this.cfg = saved; this.status = '已保存' }
      else this.status = '保存失败'
    },
    async editTask() {
      if (!this.ime) { this.status = '无输入法'; return }
      try {
        const text = await this.ime.open({ text: this.task, placeholder: '输入任务', maxlength: 2000 })
        if (text !== null && text !== undefined) this.task = text
      } catch (e) { this.status = '输入失败' }
    },
    async editUrl() {
      if (!this.ime) return
      const text = await this.ime.open({ text: this.form.url, placeholder: '网关地址', maxlength: 200 })
      if (text) this.form.url = text
    },
    async editToken() {
      if (!this.ime) return
      const text = await this.ime.open({ text: '', placeholder: '粘贴令牌', maxlength: 200 })
      if (text) this.form.token = text
    },
    applySettings() {
      const saved = saveCfg({ url: this.form.url, token: this.form.token, model: this.cfg.model,
        permission: this.cfg.permission, workspace: this.cfg.workspace,
        customModels: this.cfg.customModels, lastSession: this.cfg.lastSession })
      if (!saved) { this.status = '保存失败'; return }
      this.cfg = saved
      this.cfgOk = true
      this.panel = ''
      this.status = '已保存'
      this.refreshModels()
    },
    async pickPen(mode) {
      try {
        await setPenMode(this.cfg, mode)
        this.penMode = mode
        this.panel = ''
        this.status = '笔执行：' + this.penLabel
        this.startPenPoll()
      } catch (e) { this.status = '设置失败' }
    },
    startPenPoll() {
      if (this.penTimer) clearTimeout(this.penTimer)
      this.penTimer = setTimeout(() => this.penLoop(), 1500)
    },
    async penLoop() {
      if (!this.cfgOk) return
      try {
        const data = await penPoll(this.cfg, 5)
        if (data.mode && data.mode !== this.penMode) this.penMode = data.mode
        if (data.command) {
          if (this.penMode === 'auto') {
            await this.runPenCommand(data.command)
          } else if (this.penMode === 'review') {
            this.pendingId = data.command.id
            this.pendingCmd = data.command.cmd
            this.panel = 'review'
          }
        }
      } catch (e) {}
      this.penTimer = setTimeout(() => this.penLoop(), 1200)
    },
    async runPenCommand(cmd) {
      const r = await runShell(cmd.cmd)
      try { await penResult(this.cfg, cmd.id, r.out.slice(0, 60000), r.code) } catch (e) {}
    },
    async approveCmd() {
      const id = this.pendingId
      const cmd = this.pendingCmd
      this.panel = ''
      this.pendingId = ''
      this.pendingCmd = ''
      if (id) await this.runPenCommand({ id: id, cmd: cmd })
    },
    async rejectCmd() {
      const id = this.pendingId
      this.panel = ''
      this.pendingId = ''
      this.pendingCmd = ''
      if (id) {
        try { await penResult(this.cfg, id, '用户拒绝了该命令', 1) } catch (e) {}
      }
    },
    plain(text) {
      return String(text || '')
        .replace(/```[a-zA-Z]*\n?/g, '')
        .replace(/\*\*([^*]+)\*\*/g, '$1')
        .replace(/`([^`]+)`/g, '$1')
    },
    setText() {
      this.visibleText = this.plain(this.answer)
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
      this.lastTask = task
      this.streaming = false
      this.pushMsg('user', task)
      this.setText()
      startTask(this.cfg, {
        task: task,
        model: this.cfg.model || '',
        permission: this.cfg.permission || 'auto',
        workspace: this.cfg.workspace || '',
        reasoning: this.cfg.reasoning || 'auto',
        resume: this.cfg.lastSession || ''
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
          if (st.timeline && st.timeline.length) this.applyTimeline(st.timeline)
          if (st.text !== this.answer) {
            this.answer = st.text || ''
            this.setText()
          }
          if (st.sessionId && st.sessionId !== this.cfg.lastSession) {
            this.cfg.lastSession = st.sessionId
          }
          if (st.status === 'done' || st.status === 'failed') {
            this.busy = false
            this.status = st.status === 'done' ? '完成' : ('失败：' + st.exitCode)
            if (st.meta && st.meta.output_tokens) this.usage = st.meta.output_tokens + ' tokens'
            this.setText()
            this.streaming = false
            this.persist()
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

// 同步 exec 会阻塞主线程，这里全部用异步 + 落盘结果
import { bilinet } from '../../services/native.js'
async function runShell(cmd) {
  const stamp = String(Date.now())
  const script = '/tmp/pen-' + stamp + '.sh'
  const outFile = '/tmp/pen-' + stamp + '.out'
  try {
    bilinet.writeFile(script, '#!/bin/sh\n' + String(cmd) + '\n')
  } catch (e) {
    return { out: '写入脚本失败: ' + (e && e.message ? e.message : e), code: 1 }
  }
  const codeFile = '/tmp/pen-' + stamp + '.code'
  try {
    await bilinet.execAsync('/bin/sh ' + script + ' > ' + outFile + ' 2>&1; echo $? > ' + codeFile)
  } catch (e) {
    return { out: '执行失败: ' + (e && e.message ? e.message : e), code: 1 }
  }
  let out = ''
  let code = 0
  try { out = String(bilinet.readFile(outFile) || '') } catch (e) {}
  try { code = Number(String(bilinet.readFile(codeFile) || '0').trim()) || 0 } catch (e) {}
  try { bilinet.execAsync('rm -f ' + script + ' ' + outFile + ' ' + codeFile) } catch (e) {}
  return { out: out, code: code }
}
</script>

<style>
.page { width: 960px; height: 266px; background-color: #101418; position: relative; padding-top: 0; }
.topline { position: absolute; left: 10px; top: 2px; width: 940px; flex-direction: row; align-items: center; height: 22px; }
.bar { position: absolute; left: 0; top: 24px; width: 960px; flex-direction: row; align-items: center; height: 34px; padding-left: 10px; padding-right: 10px; }
.title { color: #e8eaed; font-size: 15px; font-weight: bold; margin-right: 8px; }
.status { font-size: 12px; margin-right: 6px; }
.chip { height: 22px; padding-left: 8px; padding-right: 8px; margin-right: 6px; border-radius: 11px; background-color: #1f242c; justify-content: center; align-items: center; }
.chipText { color: #c7cdd6; font-size: 11px; }
.spacer { flex: 1; }
.body { position: absolute; left: 10px; top: 56px; width: 940px; height: 152px; }
.out { width: 940px; height: 152px; }
.line { color: #dfe3e8; font-size: 14px; line-height: 19px; }
.hint { color: #79808a; font-size: 13px; }
.you { color: #8ab4f8; font-size: 13px; line-height: 19px; margin-top: 2px; }
.meta { color: #6b7280; font-size: 11px; margin-top: 4px; }
.think { color: #9aa0a6; font-size: 12px; font-style: italic; line-height: 18px; }
.tool { color: #f6c177; font-size: 12px; line-height: 18px; }
.toolout { color: #7f8896; font-size: 12px; line-height: 17px; }
.quick { height: 22px; justify-content: center; padding-left: 2px; margin-top: 2px; background-color: #171c22; border-radius: 4px; }
.foot { position: absolute; left: 0; top: 212px; width: 960px; flex-direction: row; align-items: center; height: 44px; padding-left: 10px; padding-right: 10px; }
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
