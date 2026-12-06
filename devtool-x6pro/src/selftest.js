// selftest.js —— 自检页：自动跑一遍插件 API，把结果打在屏幕上
// 用途：① 验证插件在真机上是否正常工作 ② 用户现场排查
import { BasePage } from './BasePage.js';
import SelfTestComponent from './SelfTest.js';

function attach(page, comp) {
  try {
    if (page && typeof page.setRootComponentOptions === 'function') {
      page.setRootComponentOptions(comp);
      return;
    }
  } catch (e) { try { console.warn('[devtool-ui] selftest attach 抛错 ' + e); } catch (e2) {} }
}

class PageSelfTest extends BasePage {
  onLoad(options) {
    super.onLoad(options);
    attach(this, SelfTestComponent);
  }
  onNewOptions(options) {
    super.onNewOptions(options);
    attach(this, SelfTestComponent);
  }
}

export default PageSelfTest;
