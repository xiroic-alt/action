// BasePage.js —— 页面基类（照 PenTerm 9.x 真机验证版：挂载调用必须写在基类里）
import Component from './Component.js';

class ResourcePage extends $falcon.Page {
  constructor() {
    super();
    this.falconOnTokens = [];
    this.timeoutTokens = new Set();
    this.intervalTokens = new Set();
  }
  on(name, callback) {
    const token = $falcon.on(name, callback);
    this.falconOnTokens.push([token, name]);
    return token;
  }
  off(name, callbackOrToken) {
    $falcon.off(name, callbackOrToken);
    this.falconOnTokens = this.falconOnTokens.filter((item) => item[0] !== callbackOrToken);
  }
  setTimeout(callback, delay) {
    const token = setTimeout(() => { this.timeoutTokens.delete(token); callback(); }, delay);
    this.timeoutTokens.add(token);
    return token;
  }
  clearTimeout(token) { clearTimeout(token); this.timeoutTokens.delete(token); }
  setInterval(callback, delay) {
    const token = setInterval(callback, delay);
    this.intervalTokens.add(token);
    return token;
  }
  clearInterval(token) { clearInterval(token); this.intervalTokens.delete(token); }
  sleep(delay) { return new Promise((resolve) => this.setTimeout(resolve, delay)); }
  release() {
    this.falconOnTokens.forEach((item) => { try { $falcon.off(item[1], item[0]); } catch (e) {} });
    this.falconOnTokens = [];
    this.timeoutTokens.forEach((token) => clearTimeout(token));
    this.intervalTokens.forEach((token) => clearInterval(token));
    this.timeoutTokens.clear();
    this.intervalTokens.clear();
  }
}

function attachRoot(page) {
  try {
    if (page && typeof page.setRootComponentOptions === 'function') {
      page.setRootComponentOptions(Component);
      return true;
    }
  } catch (e) { try { console.warn('[sshsw-ui] setRootComponentOptions 抛错 ' + e); } catch (e2) {} }
  return false;
}

export class BasePage extends ResourcePage {
  onLoad(options) {
    try { super.onLoad(options); } catch (e) {}
    this.options = options || {};
    try { console.warn('[sshsw-ui] BasePage.onLoad'); } catch (e) {}
    attachRoot(this);
  }
  onNewOptions(options) {
    try { super.onNewOptions(options); } catch (e) {}
    this.options = options || {};
    attachRoot(this);
  }
  onShow() {
    try { super.onShow(); } catch (e) {}
    if (this.$root && this.$root.onShow) this.$root.onShow();
  }
  onHide() {
    try { super.onHide(); } catch (e) {}
    if (this.$root && this.$root.onHide) this.$root.onHide();
  }
  onUnload() {
    try {
      try { super.onUnload(); } catch (e) {}
      if (this.$root && this.$root.onUnload) this.$root.onUnload();
    } finally {
      this.release();
    }
  }
  beforeVueInstantiate(Vue) {
    if (super.beforeVueInstantiate) super.beforeVueInstantiate(Vue);
    Vue.prototype.$workspace = globalThis.$workspace;
    Vue.prototype.$appid = globalThis.$appid;
  }
}
export default BasePage;
