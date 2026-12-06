/*
 * 运行期机型识别。
 *
 * 依据 bs_haasui 开发文档《多机型适配》的"运行期识别"一节:
 *   三条来源, 都不跑 shell:
 *     1) System.deviceIdentity() —— product code (如 YDPX7-1)、固件、SKU、
 *        分辨率、dtModel、dtCompatible。固件上报给激活服务的就是它, 首选。
 *     2) /proc/device-tree/model —— 板级名 (如 Rockchip RK3562 ORANGE LP4 V10 Board),
 *        换成与固件 get_pcba_version 同口径的 board 名。
 *     3) /proc/device-tree/compatible —— SoC (如 rockchip,rk3562-orange-v10 -> RK3562),
 *        兜底, 也用于能力判断。
 *   解析优先级是 【product -> board -> 原始值】, 认不出来时显示原始值, 【不猜】——
 *   猜错的机型名会让人按错误的界面基准调布局。
 *
 * 这里不自己读 /proc (那需要文件模块), 而是问平台层要:
 *   - 固件 env.custom.deviceIdentity (首选, 各固件字段名有出入, 逐个探测);
 *   - 平台层的 systemInfo (RK 由自研原生库读 device-tree, CVI 由固件 jsapi 提供)。
 */

/* env.custom 下可能承载 deviceIdentity 的字段名 */
var IDENTITY_KEYS = ['deviceIdentity', 'deviceidentity', 'device_info', 'deviceInfo']

/* product code 类字段 (机型标识, 优先级最高) */
var PRODUCT_KEYS = ['productCode', 'product_code', 'product', 'modelCode', 'dtModel', 'model']
/* 板级名类字段 */
var BOARD_KEYS = ['boardModel', 'board', 'pcba', 'dtPcba', 'pcbaVersion']
/* SoC 类字段 */
var SOC_KEYS = ['soc', 'socModel', 'dtCompatible', 'compatible', 'platform']
/* 其它展示用事实 */
var EXTRA_KEYS = [
  ['sku', 'sku'],
  ['firmwareVersion', 'firmwareVersion'],
  ['osVersion', 'osVersion'],
  ['screenWidth', 'screenWidth'],
  ['screenHeight', 'screenHeight'],
]

function firstString(obj, keys) {
  if (!obj) return ''
  for (var i = 0; i < keys.length; i++) {
    var v = obj[keys[i]]
    if (typeof v === 'string' && v) return v
    if (typeof v === 'number' && isFinite(v)) return String(v)
  }
  return ''
}

/* 从 device-tree compatible 里取 SoC: "rockchip,rk3562-orange-v10" -> "RK3562" */
function socFromCompatible(compatible) {
  if (!compatible) return ''
  /*
   * 注意 alternation 的顺序: 必须让更长的模式在前。
   * 写成 /^(rk|rk3562|...)/ 时 "rk3562" 会先命中 "rk", 之后被长度过滤掉 -> 恒为空。
   */
  var re = /^(rk\d{4}|rv\d{4}|cv\d{4}|cv\d{3}[a-z]?|mt\d{4}|sprd\d+|unisoc|allwinner|amlogic)/
  var parts = String(compatible).split(',')
  for (var i = 0; i < parts.length; i++) {
    var p = parts[i].trim().toLowerCase()
    var m = re.exec(p)
    if (m) return m[1].toUpperCase()
  }
  return ''
}

function identityFromEnv() {
  try {
    var env = globalThis.$falcon && globalThis.$falcon.env
    if (!env) return null
    var custom = env.custom || {}
    for (var i = 0; i < IDENTITY_KEYS.length; i++) {
      var id = custom[IDENTITY_KEYS[i]]
      if (id && typeof id === 'object') return id
    }
    /* 有些固件把字段平铺在 env.custom 上, 没有 deviceIdentity 这层包装 */
    return custom
  } catch (e) {
    return null
  }
}

/*
 * 获取机型身份。
 * 返回:
 *   { model, source, product, board, soc, sku, firmwareVersion, screenWidth, screenHeight, raw }
 * source 取值: product / board / raw —— 认不出就回退 raw, 不猜。
 */
export function deviceIdentity() {
  var out = {
    model: '',
    source: 'raw',
    product: '',
    board: '',
    soc: '',
    sku: '',
    firmwareVersion: '',
    screenWidth: '',
    screenHeight: '',
    raw: '',
  }
  var id = identityFromEnv()
  if (id) {
    out.product = firstString(id, PRODUCT_KEYS)
    out.board = firstString(id, BOARD_KEYS)
    out.soc = firstString(id, SOC_KEYS)
    if (out.soc && out.soc.indexOf(',') >= 0) out.soc = socFromCompatible(out.soc)
    for (var i = 0; i < EXTRA_KEYS.length; i++) {
      var v = id[EXTRA_KEYS[i][0]]
      if (v != null && v !== '') out[EXTRA_KEYS[i][1]] = String(v)
    }
    out.raw = out.product || out.board || out.soc || ''
  }
  /* 优先级: product -> board -> 原始值 */
  if (out.product) {
    out.model = out.product
    out.source = 'product'
  } else if (out.board) {
    out.model = out.board
    out.source = 'board'
  } else if (out.soc) {
    out.model = out.soc
    out.source = 'raw'
  } else if (out.raw) {
    out.model = out.raw
    out.source = 'raw'
  }
  return out
}

/* 界面展示用的一行文案 */
export function deviceIdentityLine() {
  var d = deviceIdentity()
  if (!d.model) return '未识别机型'
  var label = d.source === 'product' ? '' : (d.source === 'board' ? '(板级)' : '(原始值)')
  return d.model + label
}

/*
 * 异步补充: 从平台层的 systemInfo 拿 device-tree 事实(板型/SoC)。
 * 固件 env 没给时用它兜底; 仍认不出就保持原值, 【不猜】。
 */
export async function enrichDeviceIdentity(systemInfo) {
  var d = deviceIdentity()
  try {
    var si = systemInfo
    if (!si) {
      var mod = await import('./net.js')
      si = await mod.systemInfo()
    }
    if (si && typeof si === 'object') {
      if (!d.product) d.product = firstString(si, PRODUCT_KEYS)
      if (!d.board) d.board = firstString(si, BOARD_KEYS)
      if (!d.soc) d.soc = socFromCompatible(firstString(si, SOC_KEYS))
      if (!d.sku && si.sku) d.sku = String(si.sku)
      if (!d.firmwareVersion && si.firmwareVersion) d.firmwareVersion = String(si.firmwareVersion)
      if (!d.screenWidth && si.screenWidth) d.screenWidth = String(si.screenWidth)
      if (!d.screenHeight && si.screenHeight) d.screenHeight = String(si.screenHeight)
      if (!d.raw) d.raw = d.product || d.board || d.soc || ''
      if (d.product) {
        d.model = d.product
        d.source = 'product'
      } else if (d.board) {
        d.model = d.board
        d.source = 'board'
      } else if (d.soc) {
        d.model = d.soc
        d.source = 'raw'
      }
    }
  } catch (e) {}
  return d
}
