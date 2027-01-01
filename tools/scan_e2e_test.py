#!/usr/bin/env python3
"""OpenFalcon PenChat 扫描功能一条龙自动测试（无需人工划扫）。

流程：安装/校验 -> 启动应用 -> 进入扫描页 -> 回放 PGM 帧序列（模拟按压/划动/松手）
-> 等待拼图 -> 校验输出图片 -> 校验“重扫/用图/退出”按钮 -> 输出 PASS/FAIL。
"""
import argparse, json, os, shlex, struct, subprocess, sys, time

CLI = "/userdisk/openfalcon/current/bin/miniapp_cli"
SCANNER_PKG = "/userdisk/miniapp/data/mini_app/pkg/8001865309000004"
APP_PKG = "/userdisk/miniapp/data/mini_app/pkg/org.openpen.penchat"

def run_ssh(pen, cmd, timeout=90, data=None):
    args = ["sshpass", "-e", "ssh", "-p", str(pen["port"]),
            "-o", "StrictHostKeyChecking=no", "-o", "ConnectTimeout=8",
            f'{pen["user"]}@{pen["host"]}', cmd]
    env = dict(os.environ, SSHPASS=pen["password"])
    r = subprocess.run(args, input=data, capture_output=True, timeout=timeout, env=env)
    return r.returncode, r.stdout.decode("utf-8", "ignore"), r.stderr.decode("utf-8", "ignore")

def ev(pen, expr, timeout=40):
    rc, out, err = run_ssh(pen, f"{CLI} eval {shlex.quote(expr)}", timeout=timeout)
    if rc != 0:
        raise RuntimeError(f"eval failed: {err.strip()[:200]}")
    try:
        return json.loads(out.strip()).get("result")
    except Exception:
        return out.strip()

def ui_state(pen):
    expr = ("var vm=__of_top_vm(); var sv=vm.$children.find(function(c){return c.$options.name==='ScanView';});"
            "sv ? JSON.stringify({label:sv.statusLabel,image:sv.imagePath||'',ready:!!sv.ready,page:vm.page}) : JSON.stringify({page:vm.page,noScan:true})")
    s = ev(pen, expr)
    try:
        return json.loads(s)
    except Exception:
        return {"raw": s}

def dom(pen):
    rc, out, err = run_ssh(pen, f"{CLI} dumpDom", timeout=30)
    return json.loads(out)

def find_clickable(root, text):
    def has(n):
        if n.get("txt") == text:
            return True
        return any(has(c) for c in n.get("children", []))
    def walk(n, ax, ay):
        ax += n.get("x", 0); ay += n.get("y", 0)
        if n.get("clk") and has(n) and n.get("w", 0) > 8 and n.get("h", 0) > 8:
            return (ax + n["w"] / 2.0, ay + n["h"] / 2.0)
        for c in n.get("children", []):
            r = walk(c, ax, ay)
            if r: return r
        return None
    return walk(root, 0, 0)

def tap(pen, x, y):
    run_ssh(pen, f"{CLI} tap {int(x)} {int(y)}", timeout=20)

def wait_ready(pen, timeout=30):
    end = time.time() + timeout
    while time.time() < end:
        st = ui_state(pen)
        if st.get("ready"):
            return True
        time.sleep(1)
    return False

def wait_image(pen, timeout=45):
    end = time.time() + timeout
    while time.time() < end:
        st = ui_state(pen)
        if st.get("image"):
            return st["image"]
        time.sleep(1)
    return ""

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--ip", default=os.environ.get("PEN_IP", ""))
    ap.add_argument("--password", default=os.environ.get("PEN_PASSWORD", ""))
    ap.add_argument("--app", default="")
    ap.add_argument("--scanner", default="")
    ap.add_argument("--frames", default="")
    ap.add_argument("--replay-dir", default="/tmp/penchat-replay")
    ap.add_argument("--skip-install", action="store_true")
    a = ap.parse_args()
    pen = {"host": a.ip, "port": 2222, "user": "root", "password": a.password}
    results = []

    def report(name, ok, detail=""):
        results.append((name, ok, detail))
        print(("PASS" if ok else "FAIL"), name, "-", detail, flush=True)

    # 1) 连接
    rc, out, err = run_ssh(pen, "echo ok")
    report("ssh_connect", rc == 0 and "ok" in out, err.strip()[:100])
    if rc != 0: return finish(results)

    # 2) 安装扫描器/应用
    if not a.skip_install:
        if a.scanner:
            rc, _, err = run_ssh(pen, "cat > /tmp/pc-scanner-new", data=open(a.scanner, "rb").read())
            if rc != 0:
                report("upload_scanner", False, err.strip()[:100])
            rc, out, err = run_ssh(pen, f"""
for p in $(ps | grep penchat-scanner | grep -v grep | awk '{{print $1}}'); do kill -9 $p 2>/dev/null; done
for d in a b; do [ -d {SCANNER_PKG}/$d/assets/bin ] && cp /tmp/pc-scanner-new {SCANNER_PKG}/$d/assets/bin/penchat-scanner && chmod 755 {SCANNER_PKG}/$d/assets/bin/penchat-scanner; done
rm -f /tmp/pc-scanner-new
sha256sum {SCANNER_PKG}/a/assets/bin/penchat-scanner | cut -c1-12
""")
            expected = __import__("hashlib").sha256(open(a.scanner, "rb").read()).hexdigest()[:12]
            report("install_scanner", rc == 0 and expected in out, out.strip()[-12:])
        if a.app:
            rc, _, err = run_ssh(pen, "cat > /tmp/pc-app.amr", data=open(a.app, "rb").read())
            rc, out, err = run_ssh(pen, f"""
for d in a b; do [ -d {APP_PKG}/$d ] || continue; rm -rf {APP_PKG}/$d/libs; unzip -o -q /tmp/pc-app.amr -d {APP_PKG}/$d; done
rm -f /tmp/pc-app.amr; echo ok
""")
            report("install_app", rc == 0, out.strip()[-20:])

    # 3) 回放帧
    if a.frames:
        rc, _, err = run_ssh(pen, "cat > /tmp/pc-frames.tar.gz", data=open(a.frames, "rb").read(), timeout=180)
        rc, out, err = run_ssh(pen, f"rm -rf {a.replay_dir} && mkdir -p {a.replay_dir} && gzip -dc /tmp/pc-frames.tar.gz | tar x -C {a.replay_dir} --strip-components=1 && ls {a.replay_dir} | wc -l")
        report("install_frames", rc == 0, out.strip()[-10:])

    # 4) 启动应用并进入扫描页
    rc, out, err = run_ssh(pen, f"""
PID=$(ps -ef | awk '/slots\\/x6p.*miniapp/ && !/awk/ {{print $1}}' | head -1); [ -n "$PID" ] && kill $PID 2>/dev/null; sleep 4
/userdisk/openfalcon/bin/of-agent switch >/dev/null 2>&1; sleep 8
{CLI} start org.openpen.penchat >/dev/null 2>&1; sleep 6
{CLI} eval 'try{{__of_top_vm().finishOnboarding()}}catch(e){{}}; __of_top_vm().openScanPage(); "ok"'
""", timeout=90)
    report("open_scan_page", rc == 0, out.strip()[-40:])
    ok = wait_ready(pen, 30)
    report("scanner_ready", ok, json.dumps(ui_state(pen), ensure_ascii=False)[:120])

    # 5) 自动回放扫描
    ev(pen, f"var vm=__of_top_vm(); var sv=vm.$children.find(function(c){{return c.$options.name==='ScanView';}}); sv.startReplay({json.dumps(a.replay_dir)}); 'started'")
    img = wait_image(pen, 60)
    report("replay_produces_image", bool(img), img)

    if img:
        # binary-safe via base64
        rc2, b64, err2 = run_ssh(pen, f"base64 {shlex.quote(img)}", timeout=60)
        import base64 as b64m
        try:
            data = b64m.b64decode("".join(b64.split()))
            w, h = struct.unpack(">II", data[16:24])
            report("image_dimensions", w >= 1400 and 380 <= h <= 560, f"{w}x{h}")
        except Exception as e:
            report("image_dimensions", False, str(e)[:80])

    # 6) 重扫按钮
    rc, out, err = run_ssh(pen, f"{CLI} dumpDom", timeout=30)
    root = json.loads(out)["root"]
    pt = find_clickable(root, "重扫")
    if pt:
        tap(pen, pt[0], pt[1]); time.sleep(3)
        st = ui_state(pen)
        report("rescan_button", st.get("image", "x") == "" and st.get("ready"), json.dumps(st, ensure_ascii=False)[:120])
    else:
        report("rescan_button", False, "header button not found")

    # 7) 用图按钮（再回放一次）
    ev(pen, f"var vm=__of_top_vm(); var sv=vm.$children.find(function(c){{return c.$options.name==='ScanView';}}); sv.startReplay({json.dumps(a.replay_dir)}); 'started'")
    img2 = wait_image(pen, 60)
    if img2:
        rc, out, err = run_ssh(pen, f"{CLI} dumpDom", timeout=30)
        root = json.loads(out)["root"]
        pt = find_clickable(root, "用图")
        if pt:
            tap(pen, pt[0], pt[1]); time.sleep(3)
            st = ev(pen, "var vm=__of_top_vm(); JSON.stringify({page:vm.page,pending:vm.pendingImages.length})")
            try:
                j = json.loads(st)
                report("use_image_button", j.get("page") == "chat" and j.get("pending", 0) > 0, st[:120])
            except Exception:
                report("use_image_button", False, st[:120])
        else:
            report("use_image_button", False, "header button not found")
    else:
        report("use_image_button", False, "second replay produced no image")

    # 8) 返回按钮
    ev(pen, "var vm=__of_top_vm(); vm.openScanPage(); 'opened'"); time.sleep(3)
    rc, out, err = run_ssh(pen, f"{CLI} dumpDom", timeout=30)
    root = json.loads(out)["root"]
    pt = find_clickable(root, "‹")
    if pt:
        tap(pen, pt[0], pt[1]); time.sleep(2)
        page = ev(pen, "var vm=__of_top_vm(); vm.page")
        report("back_button", page == "chat", str(page))
    else:
        report("back_button", False, "back arrow not found")

    return finish(results)

def finish(results):
    ok = all(r[1] for r in results)
    print("\n===== RESULT:", "PASS" if ok else "FAIL", "=====")
    for name, passed, detail in results:
        print(("PASS" if passed else "FAIL"), name, "-", detail)
    return 0 if ok else 1

if __name__ == "__main__":
    sys.exit(main())
