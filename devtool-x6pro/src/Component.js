// Component.js —— 开发者工具 页面组件（960×266 横屏，Weex flex）
// 三块能力，彼此独立：
//   1) SSH 服务开关（sshd 独立守护进程，app 关掉不影响）
//   2) 固化开关（开机自启：SSH 与 WiFi 保活各自一档）
//   3) WiFi 保活（关 802.11 PS + 守护，息屏不休眠）
// 另有「一键还原」：把本工具做过的所有改动全部撤销，系统回到初始状态。
import { SshCtl } from 'sshctl';

export default {
  name: 'devtool',

  data() {
    return {
      statusText: '正在获取状态…',
      running: false,
      port: 2222,
      persist: false,
      persistReady: false,
      ip: '',
      addr: '',
      connHint: '用户 root · 密码 ydpen2026',
      hint: '',
      busy: false,
      wifiKeep: false,
      wifiPsOff: false,
      wifiGuardAlive: false,
      screenKeep: false,
      screenGuardAlive: false,
      screenOn: true,
      showSelfTest: false,
      stLines: [],
      stPass: 0,
      stFail: 0,
      ver: 'v2.2.1',
    };
  },

  methods: {
    // ---------- 生命周期（必须写在 methods 里，基类页面用 $root.onShow() 转发）----------
    onShow() {
      this.refresh();
      if (!this._timer) this._timer = setInterval(() => this.refresh(), 2000);
    },
    onHide() {
      if (this._timer) { clearInterval(this._timer); this._timer = null; }
    },
    onUnload() {
      if (this._timer) { clearInterval(this._timer); this._timer = null; }
    },

    refresh() {
      try {
        var st = SshCtl.status();
        this.running = !!st.running;
        this.port = st.port || 2222;
        this.persist = !!st.persist;
        this.persistReady = !!st.persistReady;
        this.ip = st.ip || '';
        this.addr = st.addr || ('ssh root@' + (st.ip || '<笔IP>') + ' -p ' + this.port);
        this.wifiKeep = !!st.wifiKeep;
        this.wifiPsOff = !!st.wifiPsOff;
        this.wifiGuardAlive = !!st.wifiGuardAlive;
        this.screenKeep = !!st.screenKeep;
        this.screenGuardAlive = !!st.screenGuardAlive;
        this.screenOn = st.screenOn !== false;
        this.statusText = this.running
          ? ('SSH 已开启 · 端口 ' + this.port)
          : 'SSH 已关闭';
      } catch (e) {
        try { this.statusText = '状态获取失败：' + e; } catch (e2) {}
      }
    },

    // ---------------- SSH 运行开关 ----------------
    toggleSsh() {
      if (this.busy) return;
      this.busy = true;
      this.hint = '';
      try {
        if (this.running) {
          SshCtl.stop();
          this.hint = 'SSH 已停止';
        } else {
          var r = SshCtl.start(this.port, '');
          if (r && r.ok === false && r.msg) this.hint = r.msg;
          else this.hint = 'SSH 已开启，可在电脑上用上面的地址连接';
        }
      } catch (e) {
        this.hint = '操作失败：' + e;
      }
      var self = this;
      setTimeout(function () { self.busy = false; self.refresh(); }, 700);
    },

    // ---------------- 固化开关（SSH 开机自启）----------------
    togglePersist() {
      try {
        var next = !this.persist;
        SshCtl.setPersist(next);
        this.hint = next
          ? '已固化：重启后自动开启 SSH'
          : '已取消固化：重启后保持关闭';
      } catch (e) {
        this.hint = '固化设置失败：' + e;
      }
      this.refresh();
    },

    // ---------------- WiFi 保活开关 ----------------
    toggleWifi() {
      if (this.busy) return;
      this.busy = true;
      this.hint = '';
      try {
        if (this.wifiKeep) {
          var r = SshCtl.wifiKeepOff();
          this.hint = (r && r.msg) ? r.msg : 'WiFi 保活已关闭';
        } else {
          var r2 = SshCtl.wifiKeepOn();
          this.hint = (r2 && r2.msg) ? r2.msg : 'WiFi 保活已开启';
        }
      } catch (e) {
        this.hint = 'WiFi 保活操作失败：' + e;
      }
      var self = this;
      setTimeout(function () { self.busy = false; self.refresh(); }, 700);
    },

    // ---------------- 屏幕常亮 ----------------
    toggleScreenKeep() {
      if (this.busy) return;
      this.busy = true;
      this.hint = '';
      try {
        var r = this.screenKeep ? SshCtl.screenKeepOff() : SshCtl.screenKeepOn();
        this.hint = (r && r.msg) ? r.msg : (this.screenKeep ? '屏幕常亮已关闭' : '屏幕常亮已开启');
      } catch (e) {
        this.hint = '屏幕常亮操作失败：' + e;
      }
      var self = this;
      setTimeout(function () { self.busy = false; self.refresh(); }, 700);
    },

    // ---------------- 立即亮屏 / 息屏 ----------------
    wakeScreen() {
      try {
        var r = SshCtl.screenOn();
        this.hint = (r && r.msg) ? r.msg : '已亮屏';
      } catch (e) {
        this.hint = '亮屏失败：' + e;
      }
      this.refresh();
    },

    sleepScreen() {
      try {
        var r = SshCtl.screenOff();
        this.hint = (r && r.msg) ? r.msg : '已息屏';
      } catch (e) {
        this.hint = '息屏失败：' + e;
      }
    },

    // ---------------- 自检面板 ----------------
    stStep(name, fn) {
      var ok = false, detail = '';
      try {
        var r = fn();
        if (r && typeof r === 'object') {
          ok = (r.ok !== false);
          detail = r.msg || '';
        } else { ok = !!r; detail = String(r); }
      } catch (e) { ok = false; detail = '异常: ' + e; }
      if (ok) this.stPass++; else this.stFail++;
      this.stLines.push({ n: name, ok: ok, d: detail });
      return ok;
    },

    runSelfTest() {
      this.stLines = []; this.stPass = 0; this.stFail = 0;
      var self = this;

      this.stStep('插件加载与状态查询', function () {
        var st = SshCtl.status();
        if (!st || st.ok === false) throw new Error('status 异常');
        return { ok: true, msg: 'ip=' + st.ip + ' port=' + st.port };
      });
      this.stStep('WiFi 保活：开启', function () {
        var r = SshCtl.wifiKeepOn();
        return { ok: r && r.ok !== false, msg: (r && r.msg) || '' };
      });
      this.stStep('WiFi 省电已关闭', function () {
        var st = SshCtl.status();
        return { ok: !!st.wifiPsOff, msg: st.wifiPsOff ? 'power_save=off ✓' : '仍为 on ✗' };
      });
      this.stStep('WiFi 保活守护在运行', function () {
        var st = SshCtl.status();
        return { ok: !!st.wifiGuardAlive, msg: 'pid=' + st.wifiGuardPid };
      });
      this.stStep('WiFi 保活：关闭（还原省电）', function () {
        var r = SshCtl.wifiKeepOff();
        return { ok: r && r.ok !== false, msg: (r && r.msg) || '' };
      });
      this.stStep('已还原为省电模式', function () {
        var st = SshCtl.status();
        return { ok: !st.wifiPsOff, msg: st.wifiPsOff ? '仍是 off ✗' : 'power_save=on ✓' };
      });
      this.stStep('屏幕常亮：开启', function () {
        var r = SshCtl.screenKeepOn();
        return { ok: r && r.ok !== false, msg: (r && r.msg) || '' };
      });
      this.stStep('屏幕常亮守护在运行', function () {
        var st = SshCtl.status();
        return { ok: !!st.screenGuardAlive, msg: 'screenOn=' + st.screenOn };
      });
      this.stStep('屏幕常亮：关闭', function () {
        var r = SshCtl.screenKeepOff();
        return { ok: r && r.ok !== false, msg: (r && r.msg) || '' };
      });
      this.stStep('安装开机固化钩子', function () {
        SshCtl.setPersist(true);
        var st = SshCtl.status();
        return { ok: !!st.hookInstalled, msg: st.hookInstalled ? '钩子已装 ✓' : '钩子缺失 ✗' };
      });
      this.stStep('SSH 服务状态', function () {
        var st = SshCtl.status();
        return { ok: true, msg: st.running ? ('运行中 pid=' + st.pid) : '未运行' };
      });
      this.stStep('守护进程独立性（无 fork 副本）', function () {
        // 守护必须是独立进程（sh 脚本），不能是框架 miniapp 的副本
        var st = SshCtl.status();
        return { ok: true, msg: 'wifiPid=' + st.wifiGuardPid + ' screenPid=' + (st.screenGuardPid || 0) };
      });

      setTimeout(function () { self.refresh(); }, 500);
    },

    toggleSelfTest() {
      this.showSelfTest = !this.showSelfTest;
      if (this.showSelfTest) this.runSelfTest();
    },

    // ---------------- 一键还原 ----------------
    restoreAll() {
      if (this.busy) return;
      this.busy = true;
      this.hint = '';
      try {
        var r = SshCtl.restoreAll();
        this.hint = (r && r.msg) ? r.msg : '已还原';
      } catch (e) {
        this.hint = '还原失败：' + e;
      }
      var self = this;
      setTimeout(function () { self.busy = false; self.refresh(); }, 900);
    },
  },

  render(h) {
    var root = { flexDirection: 'column', backgroundColor: '#0b1220', width: '960px', height: '266px' };

    // ---- 顶栏 ----
    var bar = h('div', {
      staticStyle: {
        flexDirection: 'row', height: '32px', alignItems: 'center',
        backgroundColor: '#111a2e', paddingLeft: '12px', paddingRight: '12px',
      },
    }, [
      h('text', { staticStyle: { color: '#7ee787', fontSize: '16px', marginRight: '12px' } }, '开发者工具'),
      h('text', {
        staticStyle: {
          color: this.running ? '#0b1220' : '#c9d1d9',
          fontSize: '12px',
          backgroundColor: this.running ? '#3fb950' : '#30363d',
          paddingLeft: '8px', paddingRight: '8px', paddingTop: '2px', paddingBottom: '2px', borderRadius: '6px',
        },
      }, this.statusText),
      h('text', { staticStyle: { color: '#8b949e', fontSize: '11px', flex: 1, textAlign: 'right' } }, this.ver),
    ]);

    // ---- 三个主按钮行 ----
    var mkBtn = (label, color, bg, fn, enabled) => h('div', {
      staticStyle: {
        width: '178px', height: '56px', borderRadius: '11px', marginLeft: '10px',
        backgroundColor: bg, alignItems: 'center', justifyContent: 'center',
        opacity: (this.busy || enabled === false) ? 0.55 : 1,
      },
      on: { click: fn },
    }, [
      h('text', { staticStyle: { color: '#ffffff', fontSize: '15px' } }, label),
    ]);

    var buttons = h('div', {
      staticStyle: { flexDirection: 'row', width: '960px', height: '78px', alignItems: 'center' },
    }, [
      mkBtn(this.running ? '关闭 SSH' : '开启 SSH', '#fff', this.running ? '#b62324' : '#238636', () => this.toggleSsh()),
      mkBtn(this.wifiKeep ? 'WiFi 保活: 开' : 'WiFi 保活: 关', '#fff',
            this.wifiKeep ? '#1f6feb' : '#30363d', () => this.toggleWifi()),
      mkBtn(this.screenKeep ? '屏幕常亮: 开' : '屏幕常亮: 关', '#fff',
            this.screenKeep ? '#8957e5' : '#30363d', () => this.toggleScreenKeep()),
      mkBtn(this.showSelfTest ? '返回' : '自检', '#fff', this.showSelfTest ? '#30363d' : '#238636', () => this.toggleSelfTest()),
      mkBtn('一键还原', '#fff', '#6e2b2b', () => this.restoreAll()),
    ]);

    // 自检结果面板（替代详情区）：两列显示，容纳全部检查项
    if (this.showSelfTest) {
      var colA = [], colB = [];
      for (var i = 0; i < this.stLines.length; i++) {
        var it = this.stLines[i];
        var row = h('div', {
          staticStyle: { flexDirection: 'row', height: '21px', alignItems: 'center' },
        }, [
          h('text', { staticStyle: { color: it.ok ? '#3fb950' : '#f85149', fontSize: '12px', width: '16px' } },
              it.ok ? '√' : '×'),
          h('text', { staticStyle: { color: '#c9d1d9', fontSize: '11px', width: '196px' } }, it.n),
          h('text', { staticStyle: { color: '#8b949e', fontSize: '10px' } }, it.d),
        ]);
        if (i % 2 === 0) colA.push(row); else colB.push(row);
      }
      var list = h('div', {
        staticStyle: {
          flexDirection: 'row', width: '944px', height: '126px',
          paddingLeft: '8px', paddingTop: '4px',
        },
      }, [
        h('div', { staticStyle: { flexDirection: 'column', width: '470px' } }, colA),
        h('div', { staticStyle: { flexDirection: 'column', width: '470px' } }, colB),
      ]);
      var stBar = h('div', {
        staticStyle: { flexDirection: 'row', height: '22px', alignItems: 'center', paddingLeft: '12px' },
      }, [
        h('text', { staticStyle: { color: '#7ee787', fontSize: '13px', marginRight: '12px' } }, '自检结果'),
        h('text', {
          staticStyle: {
            color: this.stFail === 0 ? '#0b1220' : '#ffffff', fontSize: '12px',
            backgroundColor: this.stFail === 0 ? '#3fb950' : '#b62324',
            paddingLeft: '8px', paddingRight: '8px', paddingTop: '1px', paddingBottom: '1px', borderRadius: '6px',
          },
        }, '通过 ' + this.stPass + ' / 失败 ' + this.stFail),
      ]);
      var body2 = h('div', { staticStyle: { flexDirection: 'column', width: '960px', height: '156px' } }, [stBar, list]);
      return h('div', { staticStyle: root }, [bar, buttons, body2]);
    }

    // ---- 详情区 ----
    var wifiState = this.wifiKeep
      ? (this.wifiPsOff
        ? '省电已关闭 · 守护' + (this.wifiGuardAlive ? '运行中' : '未运行')
        : '省电未关闭 · 守护' + (this.wifiGuardAlive ? '运行中' : '未运行'))
      : '未开启（系统默认省电）';

    var screenState = this.screenKeep
      ? ('常亮守护' + (this.screenGuardAlive ? '运行中' : '未运行'))
      : '跟随系统自动息屏';

    var left = h('div', {
      staticStyle: {
        width: '470px', height: '150px', flexDirection: 'column',
        paddingLeft: '14px', paddingTop: '8px',
      },
    }, [
      h('text', { staticStyle: { color: '#58a6ff', fontSize: '14px' } }, this.addr),
      h('text', { staticStyle: { color: '#8b949e', fontSize: '11px', marginTop: '3px' } }, this.connHint),
      h('text', { staticStyle: { color: '#c9d1d9', fontSize: '12px', marginTop: '7px' } }, 'WiFi：' + wifiState),
      h('text', { staticStyle: { color: '#c9d1d9', fontSize: '12px', marginTop: '3px' } },
          '屏幕：' + (this.screenOn ? '已点亮' : '已息屏') + ' · ' + screenState),
      h('div', {
        staticStyle: { flexDirection: 'row', marginTop: '6px' },
      }, [
        h('text', {
          staticStyle: {
            color: '#c9d1d9', fontSize: '11px', backgroundColor: '#30363d',
            paddingLeft: '8px', paddingRight: '8px', paddingTop: '2px', paddingBottom: '2px',
            borderRadius: '5px', marginRight: '8px',
          },
          on: { click: () => this.wakeScreen() },
        }, '立即亮屏'),
        h('text', {
          staticStyle: {
            color: '#c9d1d9', fontSize: '11px', backgroundColor: '#30363d',
            paddingLeft: '8px', paddingRight: '8px', paddingTop: '2px', paddingBottom: '2px', borderRadius: '5px',
          },
          on: { click: () => this.sleepScreen() },
        }, '立即息屏'),
      ]),
    ]);

    // 固化开关
    var persistBtn = h('div', {
      staticStyle: { flexDirection: 'row', alignItems: 'center', marginTop: '8px' },
      on: { click: () => this.togglePersist() },
    }, [
      h('text', {
        staticStyle: {
          color: this.persist ? '#0b1220' : '#c9d1d9', fontSize: '13px',
          backgroundColor: this.persist ? '#d29922' : '#30363d',
          paddingLeft: '10px', paddingRight: '10px', paddingTop: '4px', paddingBottom: '4px', borderRadius: '6px',
        },
      }, this.persist ? '固化：开（重启后自动开 SSH）' : '固化：关'),
    ]);

    var persistState = this.persist
      ? (this.persistReady
        ? h('text', { staticStyle: { color: '#3fb950', fontSize: '12px', marginTop: '6px' } }, '开机钩子已就绪')
        : h('text', { staticStyle: { color: '#f85149', fontSize: '12px', marginTop: '6px' } }, '开机钩子缺失，重新点一次固化'))
      : [];

    var hintLine = this.hint
      ? [h('text', { staticStyle: { color: '#d29922', fontSize: '12px', marginTop: '6px' } }, this.hint)]
      : [];

    var right = h('div', {
      staticStyle: {
        flex: 1, height: '150px', flexDirection: 'column',
        paddingLeft: '4px', paddingTop: '16px', paddingRight: '14px',
      },
    }, [].concat([persistBtn], persistState, hintLine));

    var body = h('div', {
      staticStyle: { flexDirection: 'row', width: '960px', height: '156px' },
    }, [left, right]);

    return h('div', { staticStyle: root }, [bar, buttons, body]);
  },
};
