/**
 * 命令风险分级。目标不是"猜出所有坏命令"，而是：
 *   1) 明显不可逆的操作必须人工确认；
 *   2) AI 不能悄悄把设备搞砖；
 *   3) 判断结果可解释（把命中的规则名回给控制台）。
 * 真正兜底的是设备端确认弹窗 + 控制台二次确认，这里只是第一道闸。
 */

const HIGH_RISK = [
  ['wipe-root', /rm\s+(-[a-zA-Z]*[rR][a-zA-Z]*\s+)?\/(\s|$|\*)/],
  ['rm-recursive-root', /rm\s+-[a-zA-Z]*r[a-zA-Z]*\s+\/(?!\w)/],
  ['format', /\bmkfs(\.\w+)?\b|\bmke2fs\b|\bwipefs\b/],
  ['dd-to-device', /\bdd\b[^|;]*\bof=\/dev\/(?!null\b)/],
  ['zero-device', />\s*\/dev\/(?!null\b)\w+/],
  ['partition', /\b(fdisk|parted|sgdisk)\b/],
  ['reboot', /\b(reboot|shutdown|poweroff|halt)\b/],
  ['write-system-part', /\b(mount\s+-o\s*r?w|remount)\b.*\/(system|vendor|boot|etc|usr)\b/],
  ['flash-ota', /\bmemoryApp\b.*--(flash|write)|\bflash_\w+|miniapp_cli\s+(upgrade|flash)\b/],
  ['fork-bomb', /:\s*\(\s*\)\s*\{\s*:\s*\|\s*:\s*&\s*\}\s*;\s*:/],
  ['passwd', /^\s*(passwd|chpasswd)\b|\/etc\/(passwd|shadow)\b/],
  ['kill-init', /\bkill(all)?\s+(-9\s+)?1\b/],
  ['rm-etc', /rm\s+[^;|]*\/etc\//],
  ['chmod-root', /chmod\s+(-R\s+)?0?777\s+\/(\s|$)/]
]

const MEDIUM_RISK = [
  ['rm-recursive', /rm\s+-[a-zA-Z]*r[a-zA-Z]*\s/],
  ['package-install', /\b(apt|apt-get|opkg|pip|npm|pnpm)\s+(install|remove|purge)\b/],
  ['service-control', /\b(systemctl|service)\s+(stop|disable|restart|mask)\b/],
  ['network-change', /\b(ip\s+link\s+set|ifconfig\s+\w+\s+down|wpa_cli\s+.*(disconnect|terminate))\b/],
  ['kill-process', /\b(pkill|killall)\b/],
  ['sudo-su', /^(sudo|su)\s/]
]

function firstMatch(table, cmd) {
  for (const [name, re] of table) {
    if (re.test(cmd)) return name
  }
  return null
}

export function classifyCommand(cmd) {
  const text = String(cmd || '')
  const high = firstMatch(HIGH_RISK, text)
  if (high) return { level: 'high', reason: high }
  const medium = firstMatch(MEDIUM_RISK, text)
  if (medium) return { level: 'medium', reason: medium }
  return { level: 'low', reason: '' }
}

/** 只有 low 能自动执行；medium 需要控制台确认一次，high 一律人工。 */
export function needsApproval(level) {
  return level !== 'low'
}
