/* PenAgent 控制台：零依赖、零构建。所有状态都从后端取，页面不做本地持久化。 */
;(function () {
  'use strict'

  const $ = (sel) => document.querySelector(sel)
  const el = (tag, cls, text) => {
    const node = document.createElement(tag)
    if (cls) node.className = cls
    if (text !== undefined) node.textContent = text
    return node
  }

  const state = {
    user: null,
    devices: [],
    tasks: [],
    tokens: [],
    authMode: 'login',
    tick: null
  }

  /* ------------------------------ 网络 ------------------------------ */

  async function api(path, { method = 'GET', body } = {}) {
    const res = await fetch(path, {
      method,
      credentials: 'same-origin',
      headers: {
        'content-type': 'application/json',
        /* 后端要求写操作带这个头：跨站表单无法自带，等于 CSRF 防线 */
        'x-requested-with': 'penagent'
      },
      body: body ? JSON.stringify(body) : undefined
    })
    const text = await res.text()
    let data = null
    try { data = text ? JSON.parse(text) : null } catch { data = { raw: text } }
    if (!res.ok) {
      const err = new Error((data && data.error) || `HTTP ${res.status}`)
      err.status = res.status
      throw err
    }
    return data
  }

  function flash(target, message) {
    const node = typeof target === 'string' ? $(target) : target
    if (!node) return
    node.textContent = message || ''
    node.classList.toggle('hidden', !message)
  }

  /* ------------------------------ 视图切换 ------------------------------ */

  function showAuth() {
    $('#authView').classList.remove('hidden')
    $('#mainView').classList.add('hidden')
  }

  function showMain() {
    $('#authView').classList.add('hidden')
    $('#mainView').classList.remove('hidden')
    $('#whoami').textContent = state.user ? `${state.user.email}${state.user.role === 'admin' ? ' · 管理员' : ''}` : ''
    const mcp = `${location.origin}/mcp`
    $('#mcpUrl').textContent = mcp
    loadDevices()
    loadTasks()
    loadTokens()
    loadAudit()
    subscribeEvents()
    if (state.tick) clearInterval(state.tick)
    state.tick = setInterval(() => {
      renderDevices()
      loadDevices().catch(() => {})
    }, 10000)
  }

  /* ------------------------------ 登录 / 注册 ------------------------------ */

  document.querySelectorAll('.tab').forEach((tab) => {
    tab.addEventListener('click', () => {
      state.authMode = tab.dataset.mode
      document.querySelectorAll('.tab').forEach((t) => t.classList.toggle('active', t === tab))
      $('#inviteRow').classList.toggle('hidden', state.authMode !== 'register' || !state.signup?.requiresInvite)
      $('#authSubmit').textContent = state.authMode === 'register' ? '注册' : '登录'
      flash('#authError', '')
    })
  })

  $('#authForm').addEventListener('submit', async (event) => {
    event.preventDefault()
    flash('#authError', '')
    const payload = {
      email: $('#authEmail').value.trim(),
      password: $('#authPassword').value
    }
    if (state.authMode === 'register') payload.inviteCode = $('#authInvite').value.trim()
    try {
      const path = state.authMode === 'register' ? '/api/auth/register' : '/api/auth/login'
      await api(path, { method: 'POST', body: payload })
      await boot()
    } catch (err) {
      flash('#authError', err.message)
    }
  })

  $('#logoutBtn').addEventListener('click', async () => {
    await api('/api/auth/logout', { method: 'POST', body: {} }).catch(() => {})
    if (state.tick) clearInterval(state.tick)
    state.user = null
    showAuth()
  })

  /* ------------------------------ 设备 ------------------------------ */

  async function loadDevices() {
    const data = await api('/api/devices')
    state.devices = data.devices || []
    renderDevices()
  }

  function formatRemain(sec) {
    if (!sec || sec <= 0) return ''
    const h = Math.floor(sec / 3600)
    const m = Math.floor((sec % 3600) / 60)
    const s = sec % 60
    if (h > 0) return `${h} 小时 ${m} 分`
    if (m > 0) return `${m} 分 ${s} 秒`
    return `${s} 秒`
  }

  function renderDevices() {
    const host = $('#devices')
    host.innerHTML = ''
    if (!state.devices.length) {
      host.appendChild(el('p', 'hint', '还没有设备。在词典笔上打开小程序 → 获取控制码 → 在上面的输入框里绑定。'))
      return
    }
    for (const device of state.devices) {
      const card = el('div', 'device')

      const row = el('div', 'row')
      const name = el('div', 'name')
      name.appendChild(el('span', `dot${device.online ? ' on' : ''}`))
      name.appendChild(document.createTextNode(device.name || device.id))
      row.appendChild(name)
      row.appendChild(el('span', 'meta', device.online ? '在线' : '离线'))
      card.appendChild(row)

      card.appendChild(el('div', 'meta', `${device.model || '未知型号'} · ${device.id}`))
      card.appendChild(el('div', 'meta', `最后心跳 ${device.lastSeenAt ? new Date(device.lastSeenAt).toLocaleString() : '从未'}`))

      const remain = device.autoRemainingSec || 0
      const stateText = remain > 0 ? `授权中，剩余 ${formatRemain(remain)}（期间命令免确认）` : '未授权：命令会被拒绝'
      const stateNode = el('div', `authstate${remain > 0 ? '' : ' off'}`, stateText)
      card.appendChild(stateNode)

      const bar = el('div', 'authbar')
      const fill = el('i')
      fill.style.width = remain > 0 ? `${Math.min(100, (remain / (24 * 3600)) * 100 * 6)}%` : '0%'
      bar.appendChild(fill)
      card.appendChild(bar)

      const actions = el('div', 'actions')
      for (const minutes of [15, 60, 480]) {
        const label = minutes === 15 ? '授权 15 分钟' : minutes === 60 ? '授权 1 小时' : '授权 8 小时'
        const btn = el('button', 'ghost small', label)
        btn.addEventListener('click', () => authorize(device.id, minutes))
        actions.appendChild(btn)
      }
      const revoke = el('button', 'ghost small', '立即收回')
      revoke.addEventListener('click', () => authorize(device.id, 0))
      actions.appendChild(revoke)

      const unbind = el('button', 'ghost small', '解绑')
      unbind.addEventListener('click', async () => {
        if (!confirm(`解绑 ${device.name || device.id}？设备需要重新配对。`)) return
        await api(`/api/devices/${device.id}`, { method: 'DELETE' }).catch((e) => alert(e.message))
        loadDevices()
      })
      actions.appendChild(unbind)
      card.appendChild(actions)

      const cmdrow = el('div', 'cmdrow')
      const input = el('input')
      input.placeholder = '要执行的命令，例如 uname -a'
      const run = el('button', 'primary small', '执行')
      run.addEventListener('click', async () => {
        if (!input.value.trim()) return
        run.disabled = true
        try {
          await api('/api/tasks', { method: 'POST', body: { deviceId: device.id, cmd: input.value.trim() } })
          input.value = ''
          loadTasks()
        } catch (err) {
          alert(err.message)
        }
        run.disabled = false
      })
      cmdrow.appendChild(input)
      cmdrow.appendChild(run)
      card.appendChild(cmdrow)

      host.appendChild(card)
    }
  }

  async function authorize(deviceId, minutes) {
    try {
      await api(`/api/devices/${deviceId}/authorize`, { method: 'POST', body: { minutes } })
      await loadDevices()
    } catch (err) {
      alert(err.message)
    }
  }

  $('#pairForm').addEventListener('submit', async (event) => {
    event.preventDefault()
    flash('#pairError', '')
    try {
      await api('/api/pairs/approve', { method: 'POST', body: { code: $('#pairCode').value.trim() } })
      $('#pairCode').value = ''
      await loadDevices()
      await loadAudit()
    } catch (err) {
      flash('#pairError', err.message)
    }
  })

  /* ------------------------------ 任务 ------------------------------ */

  async function loadTasks() {
    const data = await api('/api/tasks?limit=50')
    state.tasks = data.tasks || []
    renderTasks()
  }

  const STATE_TEXT = {
    queued: '排队中',
    running: '执行中',
    done: '完成',
    failed: '失败',
    canceled: '已取消',
    pending: '待批准'
  }

  function renderTasks() {
    const host = $('#tasks')
    host.innerHTML = ''
    if (!state.tasks.length) {
      host.appendChild(el('p', 'hint', '还没有任务。'))
      return
    }
    for (const task of state.tasks) {
      const box = el('div', 'task')
      const head = el('div', 'head')
      head.appendChild(el('span', `tag ${task.state}`, STATE_TEXT[task.state] || task.state))
      head.appendChild(el('span', '', task.origin === 'mcp' ? 'MCP' : task.origin === 'api' ? 'API' : '控制台'))
      if (task.level && task.level !== 'low') head.appendChild(el('span', 'tag', `风险 ${task.risk || task.level}`))
      if (task.viaWindow) head.appendChild(el('span', 'tag', '授权窗口内'))
      head.appendChild(el('span', '', new Date(task.createdAt).toLocaleTimeString()))
      box.appendChild(head)
      box.appendChild(el('div', 'cmd', `$ ${task.cmd}`))
      if (task.result) {
        const out = el('pre', 'out', task.result.stdout || task.result.stderr || '(无输出)')
        box.appendChild(out)
        box.appendChild(el('div', 'meta', `退出码 ${task.result.code} · 用时 ${task.result.elapsedMs}ms${task.result.truncated ? ' · 输出已截断' : ''}`))
      }
      host.appendChild(box)
    }
  }

  /* ------------------------------ 令牌 ------------------------------ */

  async function loadTokens() {
    const data = await api('/api/tokens')
    state.tokens = data.tokens || []
    const host = $('#tokenList')
    host.innerHTML = ''
    if (!state.tokens.length) host.appendChild(el('p', 'hint', '还没有令牌。'))
    for (const token of state.tokens) {
      const row = el('div', 'token')
      row.appendChild(el('span', '', `${token.name} · ${token.prefix}…`))
      const right = el('span')
      right.appendChild(el('span', 'meta', token.lastUsedAt ? `最近使用 ${new Date(token.lastUsedAt).toLocaleDateString()}` : '未使用'))
      const del = el('button', 'ghost small', '撤销')
      del.addEventListener('click', async () => {
        await api(`/api/tokens/${token.id}`, { method: 'DELETE' }).catch((e) => alert(e.message))
        loadTokens()
      })
      right.appendChild(del)
      row.appendChild(right)
      host.appendChild(row)
    }
  }

  $('#tokenForm').addEventListener('submit', async (event) => {
    event.preventDefault()
    try {
      const created = await api('/api/tokens', { method: 'POST', body: { name: $('#tokenName').value.trim() || 'default' } })
      $('#tokenName').value = ''
      const reveal = $('#tokenReveal')
      reveal.innerHTML = ''
      reveal.appendChild(el('div', '', '令牌只显示这一次，请立刻保存：'))
      const code = el('code', '', created.token)
      reveal.appendChild(code)
      reveal.classList.remove('hidden')
      loadTokens()
    } catch (err) {
      alert(err.message)
    }
  })

  /* ------------------------------ 审计 ------------------------------ */

  async function loadAudit() {
    const data = await api('/api/audit?limit=80')
    const host = $('#audit')
    host.innerHTML = ''
    for (const entry of (data.entries || []).slice().reverse()) {
      const line = el('div', '', `${new Date(entry.at).toLocaleTimeString()} · ${entry.type}${entry.cmd ? ` · ${entry.cmd}` : ''}${entry.code !== undefined ? ` · code=${entry.code}` : ''}`)
      host.appendChild(line)
    }
    if (!host.children.length) host.appendChild(el('p', 'hint', '暂无记录'))
  }

  /* ------------------------------ SSE ------------------------------ */

  let sse = null

  function subscribeEvents() {
    if (sse) sse.close()
    sse = new EventSource('/api/events')
    sse.addEventListener('task', (event) => {
      const task = JSON.parse(event.data)
      const index = state.tasks.findIndex((t) => t.id === task.id)
      if (index >= 0) state.tasks[index] = task
      else state.tasks.unshift(task)
      state.tasks = state.tasks.slice(0, 60)
      renderTasks()
    })
    sse.addEventListener('state', () => {
      loadDevices().catch(() => {})
      loadAudit().catch(() => {})
    })
  }

  /* ------------------------------ 启动 ------------------------------ */

  async function boot() {
    try {
      state.signup = await api('/api/auth/config')
    } catch { /* 配置接口失败不阻塞登录 */ }
    try {
      const me = await api('/api/auth/me')
      state.user = me.user
      showMain()
    } catch {
      showAuth()
      $('#inviteRow').classList.toggle('hidden', state.signup?.registration?.requiresInvite !== true)
    }
  }

  document.querySelectorAll('[data-copy]').forEach((btn) => {
    btn.addEventListener('click', async () => {
      const target = document.getElementById(btn.dataset.copy)
      try {
        await navigator.clipboard.writeText(target.textContent)
        btn.textContent = '已复制'
        setTimeout(() => { btn.textContent = '复制' }, 1200)
      } catch {
        alert(target.textContent)
      }
    })
  })

  boot()
})()
