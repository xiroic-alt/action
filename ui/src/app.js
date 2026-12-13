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

  /* 需求是"App 在后台也随时可控"：切后台只暂停界面刷新，
   * 轮询 worker 继续在 native 线程里跑，授权窗口也保持不变。
   * 想停就回前台点「立即收回授权」。 */
  onHide() {
    if (typeof super.onHide === 'function') super.onHide()
  }

  onShow() {
    if (typeof super.onShow === 'function') super.onShow()
  }
}

export default App
