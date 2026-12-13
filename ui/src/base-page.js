/*
 * 页面基类：统一回收定时器与事件订阅，避免退出页面后仍有回调把 UI 写坏。
 * 实测 x6pro(OS 4.3.5) 上 $falcon.Page 可能为空，直接 extends 会白屏，所以做兜底。
 */
const FalconPageBase =
  typeof $falcon !== 'undefined' && $falcon && $falcon.Page ? $falcon.Page : function FalconPageStub() {}

/**
 * 注意：页面【不要】写 `extends: BasePage`。
 * Falcon 的 mergeOptions（jsfm-nvue.js normalizeProps）要求 extends 是选项对象，
 * 传 class 会抛 "cannot read property 'props' of undefined" 并整页加载失败（黑屏）。
 * 正确做法是 app.js 里 $falcon.useDefaultBasePageClass(BasePage) 注入，页面写普通对象。
 */
export class BasePage extends FalconPageBase {
  constructor() {
    super()
    this._timers = new Set()
    this._intervals = new Set()
    this._offs = []
  }

  later(fn, ms) {
    const id = setTimeout(() => {
      this._timers.delete(id)
      fn()
    }, ms)
    this._timers.add(id)
    return id
  }

  every(fn, ms) {
    const id = setInterval(fn, ms)
    this._intervals.add(id)
    return id
  }

  on(name, callback) {
    const token = $falcon.on(name, callback)
    this._offs.push(token)
    return token
  }

  dispose() {
    for (const id of this._timers) clearTimeout(id)
    for (const id of this._intervals) clearInterval(id)
    this._timers.clear()
    this._intervals.clear()
    for (const token of this._offs) {
      try { $falcon.off(token) } catch (e) { /* 固件没实现就算了 */ }
    }
    this._offs = []
  }

  onUnload() { this.dispose() }
  onHide() { this.dispose() }
}

export default BasePage
