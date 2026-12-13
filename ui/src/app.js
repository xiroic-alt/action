import { BasePage } from './base-page.js'

/* 设计基准宽度：与 wifi-login 一致，按 960 逻辑宽排版，运行时等比缩放到真实屏宽 */
const DESIGN_WIDTH = 960

const FalconAppBase =
  typeof $falcon !== 'undefined' && $falcon && $falcon.App ? $falcon.App : function FalconAppStub() {}

class App extends FalconAppBase {
  onLaunch() {
    if (typeof super.onLaunch === 'function') super.onLaunch()
    if (typeof this.setViewPort === 'function') this.setViewPort(DESIGN_WIDTH)
    if ($falcon && typeof $falcon.useDefaultBasePageClass === 'function') {
      $falcon.useDefaultBasePageClass(BasePage)
    }
  }

  /* 页面级的 onHide 在部分固件里根本不回调，App 级的会。
   * 所以"切后台就收回授权"这类收尾动作必须写在这里，而不是页面里。 */
  onHide() {
    if (typeof super.onHide === 'function') super.onHide()
    const bridge = globalThis.__penagent
    if (bridge && typeof bridge.stopAll === 'function') bridge.stopAll({ revokeAuthorization: true })
  }

  onShow() {
    if (typeof super.onShow === 'function') super.onShow()
  }
}

export default App
