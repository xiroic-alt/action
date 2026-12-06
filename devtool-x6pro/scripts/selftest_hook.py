#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""selftest_hook.py —— 离线验证开机钩子的插入/撤销逻辑（与 sshctl.c 同一算法）

不依赖设备，可在 PC 上跑。验证：
  1) 插入位置在最后的 exit 之前（否则永远执行不到）
  2) 幂等：插两次不会叠加两行
  3) 撤销后文件与原文逐字节相同
  4) 不破坏原有脚本逻辑
"""
import sys

MARKER = "# devtool-autostart-hook"
CALL = "[ -x /userdisk/ssh/autostart.sh ] && /userdisk/ssh/autostart.sh >/dev/null 2>&1 &"
BLOCK = MARKER + "\n" + CALL + "\n"

ORIG = """#! /bin/sh

[ -f /userdisk/skip_re/skip_login.sh ] || exit 0

start() {
\tprintf "Starting test script: skip_login.sh "
    /userdisk/skip_re/skip_login.sh &
\techo "done"
}


stop() {
\tprintf "Stopping test script: skip_login.sh "
\tkillall skip_login.sh
\techo "done"
}

case "$1" in
  start)
\tstart
\t;;
  stop)
\tstop
\t;;
  restart|reload)
\trestart
\t;;
  *)
\techo "Usage: $0 {start|stop|reload|restart}"
\texit 1
esac

exit $?
"""


def insert(buf: str) -> str:
    """复刻 sshctl.c 的 ensure_boot_hook 插入逻辑"""
    if MARKER in buf:
        return buf
    n = len(buf)
    insert_at = n
    i = 0
    while i < n:
        j = buf.find("\n", i)
        if j < 0:
            j = n
        # 只认顶层 exit（行首无空白）；case 分支里缩进的 exit 不算
        if buf[i:j].startswith("exit"):
            m = i + 4
            if m >= j or buf[m] in " \t\r":
                insert_at = i
        i = j + 1 if j < n else n
    return buf[:insert_at] + BLOCK + buf[insert_at:]


def remove(buf: str) -> str:
    """复刻 sshctl.c 的 remove_boot_hook"""
    if MARKER not in buf:
        return buf
    out = []
    lines = buf.splitlines(keepends=True)
    skip_next = False
    for ln in lines:
        if skip_next:
            skip_next = False
            continue
        if MARKER in ln:
            skip_next = True
            continue
        out.append(ln)
    res = "".join(out)
    return res


def main():
    fails = []

    # 1) 插入位置正确
    got = insert(ORIG)
    if not got.rstrip().endswith("exit $?"):
        fails.append("插入后末尾不是 exit $?")
    lines = got.splitlines()
    idx_marker = [i for i, l in enumerate(lines) if MARKER in l]
    idx_exit = [i for i, l in enumerate(lines) if l.strip() == "exit $?"]
    if not idx_marker:
        fails.append("没找到标记行")
    elif not idx_exit:
        fails.append("没找到 exit $? 行")
    elif idx_marker[0] > idx_exit[-1]:
        fails.append("标记行在 exit 之后 → 永远执行不到")
    else:
        print("  ✓ 插入在最后的 exit $? 之前（行 %d < %d）" % (idx_marker[0] + 1, idx_exit[-1] + 1))

    # 2) 幂等
    again = insert(got)
    if again.count(MARKER) != 1:
        fails.append("重复插入后标记出现 %d 次" % again.count(MARKER))
    else:
        print("  ✓ 幂等：重复插入仍只有 1 处")

    # 3) 撤销后与原文逐字节相同
    back = remove(got)
    if back != ORIG:
        fails.append("撤销后与原文不一致")
        print("  ✗ 撤销后与原文不一致")
        import difflib
        for d in list(difflib.unified_diff(ORIG.splitlines(True), back.splitlines(True)))[:12]:
            print("      " + d.rstrip())
    else:
        print("  ✓ 撤销后与原文逐字节一致")

    # 4) 原有逻辑未破坏
    for key in ("start()", "skip_login.sh", "restart|reload", "killall skip_login.sh"):
        if key not in got:
            fails.append("原有内容丢失: " + key)
    print("  ✓ 原有脚本逻辑保留" if not fails else "")

    print()
    if fails:
        print("自测失败：")
        for f in fails:
            print("  - " + f)
        return 1
    print("=== 钩子逻辑自测全部通过 ✓✓✓ ===")
    return 0


if __name__ == "__main__":
    sys.exit(main())
