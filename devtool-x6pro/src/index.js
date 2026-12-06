// index.js —— 页面模块：default 导出继承 BasePage 的类
// ★ 普通Vue options 对象必须用 setRootComponentOptions（基类里已做）
import { BasePage } from './BasePage.js';
import Component from './Component.js';

function attach(page, comp) {
  try {
    if (page && typeof page.setRootComponentOptions === 'function') {
      page.setRootComponentOptions(comp);
      return;
    }
  } catch (e) { try { console.warn('[sshsw-ui] attach 抛错 ' + e); } catch (e2) {} }
}

class PageSshSwitch extends BasePage {
  onLoad(options) {
    super.onLoad(options);
    attach(this, Component);
  }
  onNewOptions(options) {
    super.onNewOptions(options);
    attach(this, Component);
  }
}

export default PageSshSwitch;
