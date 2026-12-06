// SelfTest.js —— 自检页组件：自动跑一遍插件 API，把结果打在屏幕上
import { SshCtl } from 'sshctl';

export default {
  name: 'selftest',

  data() {
    return {
      lines: [],
      done: false,
      pass: 0,
      fail: 0,
    };
  },

  methods: {
    onShow() {
      this.run();
    },

    step(name, fn) {
      var ok = false, detail = '';
      try {
        var r = fn();
        if (r && typeof r === 'object') {
          ok = (r.ok !== false);
          detail = r.msg || (r.addr || (r.running !== undefined ? ('running=' + r.running) : ''));
        } else {
          ok = !!r;
          detail = String(r);
        }
      } catch (e) {
        ok = false;
        detail = '异常: ' + e;
      }
      if (ok) this.pass++; else this.fail++;
      this.lines.push({ n: name, ok: ok, d: detail });
      return ok;
    },

    run() {
      this.lines = [];
      this.pass = 0;
      this.fail = 0;
      this.done = false;

      this.step('插件已加载 (SshCtl.status)', function () {
        var st = SshCtl.status();
        if (!st || st.ok === false) throw new Error('status 返回异常');
        return { ok: true, msg: 'ip=' + st.ip + ' port=' + st.port };
      });

      this.step('读取 WiFi 省电状态', function () {
        var st = SshCtl.status();
        return { ok: st.wifiPsOff !== undefined, msg: st.wifiPsOff ? '省电已关(off)' : '省电开着(on)' };
      });

      this.step('WiFi 保活：开启', function () {
        var r = SshCtl.wifiKeepOn();
        return { ok: r && r.ok !== false, msg: (r && r.msg) || '' };
      });

      this.step('确认省电已被关闭', function () {
        var st = SshCtl.status();
        return { ok: !!st.wifiPsOff, msg: st.wifiPsOff ? 'power_save=off ✓' : '仍是 on ✗' };
      });

      this.step('确认守护进程在运行', function () {
        var st = SshCtl.status();
        return { ok: !!st.wifiGuardAlive, msg: 'pid=' + st.wifiGuardPid };
      });

      this.step('WiFi 保活：关闭（还原系统省电）', function () {
        var r = SshCtl.wifiKeepOff();
        return { ok: r && r.ok !== false, msg: (r && r.msg) || '' };
      });

      this.step('确认已还原为省电模式', function () {
        var st = SshCtl.status();
        return { ok: !st.wifiPsOff, msg: st.wifiPsOff ? '仍是 off ✗' : 'power_save=on ✓' };
      });

      this.step('安装开机固化钩子', function () {
        SshCtl.setPersist(true);
        var st = SshCtl.status();
        return { ok: !!st.hookInstalled, msg: st.hookInstalled ? '钩子已装 ✓' : '钩子缺失 ✗' };
      });

      this.step('屏幕常亮：开启', function () {
        var r = SshCtl.screenKeepOn();
        return { ok: r && r.ok !== false, msg: (r && r.msg) || '' };
      });

      this.step('屏幕常亮守护在运行', function () {
        var st = SshCtl.status();
        return { ok: !!st.screenGuardAlive, msg: 'screenOn=' + st.screenOn };
      });

      this.step('屏幕常亮：关闭', function () {
        var r = SshCtl.screenKeepOff();
        return { ok: r && r.ok !== false, msg: (r && r.msg) || '' };
      });

      this.step('SSH 服务状态查询', function () {
        var st = SshCtl.status();
        return { ok: true, msg: st.running ? ('运行中 pid=' + st.pid) : '未运行' };
      });

      this.done = true;
    },
  },

  render(h) {
    var root = { flexDirection: 'column', backgroundColor: '#0b1220', width: '960px', height: '266px' };

    var bar = h('div', {
      staticStyle: {
        flexDirection: 'row', height: '30px', alignItems: 'center',
        backgroundColor: '#111a2e', paddingLeft: '12px', paddingRight: '12px',
      },
    }, [
      h('text', { staticStyle: { color: '#7ee787', fontSize: '15px', marginRight: '12px' } }, '开发者工具 · 自检'),
      h('text', {
        staticStyle: {
          color: this.fail === 0 ? '#0b1220' : '#ffffff',
          fontSize: '12px',
          backgroundColor: this.fail === 0 ? '#3fb950' : '#b62324',
          paddingLeft: '8px', paddingRight: '8px', paddingTop: '2px', paddingBottom: '2px', borderRadius: '6px',
        },
      }, '通过 ' + this.pass + ' / 失败 ' + this.fail),
    ]);

    var items = [];
    for (var i = 0; i < this.lines.length; i++) {
      var it = this.lines[i];
      items.push(h('div', {
        staticStyle: { flexDirection: 'row', height: '22px', alignItems: 'center', paddingLeft: '4px' },
      }, [
        h('text', {
          staticStyle: { color: it.ok ? '#3fb950' : '#f85149', fontSize: '13px', width: '22px' },
        }, it.ok ? '√' : '×'),
        h('text', { staticStyle: { color: '#c9d1d9', fontSize: '13px', width: '300px' } }, it.n),
        h('text', { staticStyle: { color: '#8b949e', fontSize: '12px' } }, it.d),
      ]));
    }

    var list = h('div', {
      staticStyle: {
        flexDirection: 'column', width: '940px', height: '230px',
        paddingLeft: '10px', paddingTop: '4px',
      },
    }, items);

    return h('div', { staticStyle: root }, [bar, list]);
  },
};
