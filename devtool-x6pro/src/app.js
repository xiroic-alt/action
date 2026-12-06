// app.js —— 开发者工具 入口（照 PenTerm 9.x 已真机验证的自研 entry 契约写）
import PageIndex from './index.js';
import Component from './Component.js';
import { BasePage } from './BasePage.js';

function __loadModuleDefault(m) { return (m && typeof m === 'object' && m.default !== undefined) ? m.default : m; }
globalThis.__loadModuleDefault = __loadModuleDefault;
function tlog(m) { try { console.warn('[devtool] A ' + m); } catch (e) {} }
var __pages = { index: Component };
class App extends $falcon.App {
  constructor() { super(); tlog('ctor'); }
  onLaunch(o) { super.onLaunch(o || {}); this.setViewPort(960); $falcon.useDefaultBasePageClass(BasePage); tlog('onLaunch ok'); }
  onShow() { super.onShow(); tlog('onShow'); }
  onHide() { super.onHide(); tlog('onHide'); }
  onDestroy() { super.onDestroy(); tlog('onDestroy'); }
}
App.meta = {
  name: '开发者工具', version: '2.1.0', isSingleJsBundle: false,
  pages: { index: 'pages/index/index.vue' },
  options: { style: { lessPaths: ['styles'] } },
};
$falcon.__pages = __pages;
$falcon.__loadModuleDefault = __loadModuleDefault;
$falcon.__KEYFRAMES = $falcon.__KEYFRAMES || {};
$falcon.__AppClazz = App;
tlog('registered');
export default App;
