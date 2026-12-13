const LEVELS = { debug: 10, info: 20, warn: 30, error: 40 }
const threshold = LEVELS[process.env.PENAGENT_LOG_LEVEL] || LEVELS.info

function line(level, args) {
  const text = args
    .map((a) => (typeof a === 'string' ? a : a instanceof Error ? a.stack || a.message : JSON.stringify(a)))
    .join(' ')
  return `${new Date().toISOString()} ${level.toUpperCase().padEnd(5)} ${text}`
}

export const log = {
  debug: (...a) => threshold <= LEVELS.debug && console.log(line('debug', a)),
  info: (...a) => threshold <= LEVELS.info && console.log(line('info', a)),
  warn: (...a) => threshold <= LEVELS.warn && console.warn(line('warn', a)),
  error: (...a) => threshold <= LEVELS.error && console.error(line('error', a))
}
