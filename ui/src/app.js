// Agent 笔客户端入口
// 生命周期必须继承 $falcon.App，否则框架在 _performAppLifeCycle 里取不到钩子。
import { bilinet } from './services/native.js'

const BUILD_TAG = 'agent-0.1.0'

class App extends $falcon.App {
  constructor() {
    super()
  }

  onLaunch(options) {
    super.onLaunch(options)
    try {
      console.log('[app] ' + BUILD_TAG + ' bilinet=' + (typeof bilinet.httpPostAsync))
    } catch (e) {
      console.warn('[app] bilinet missing: ' + (e && e.message ? e.message : e))
    }
  }

  onShow() {
    super.onShow()
  }

  onHide() {
    super.onHide()
  }

  onDestroy() {
    super.onDestroy()
  }
}

export default App
