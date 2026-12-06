#!/usr/bin/env python3
"""应用市场按系列分发：同一平台只发一个包，不重复、不按机型拆分。

.github/devices/series.json 声明 系列 -> 平台；本脚本把共享平台的系列合并成一个资产，
文件名用共享该包的系列名连接（如 S系列-X5系列.amr）。
"""
import json
import os
import pathlib
import re
import sys

root = pathlib.Path(".")
cfg = json.loads((root / ".github/devices/cfg.json").read_text())
series = json.loads((root / ".github/devices/series.json").read_text())["series"]
pkg = json.loads((root / "ui/package.json").read_text())
appid = pkg["appid"]
# 版本号优先取环境变量 (CI 的 release job 从 tag 解析后传入):
# tag 构建时 build job 会把 tag 版本写进自己工作区的 package.json 再打包,
# 产物文件名用的是【tag 版本】; 而本脚本在 release job 的全新 checkout 里运行,
# 读到的 package.json 还是仓库里的旧版本 —— 两边不一致时产物会"找不到"。
# 因此版本必须由上游显式传递, 而不是各自读文件。
ver = os.environ.get("WIFI_LOGIN_VERSION") or pkg["version"]
vn = ver.replace(".", "_")
out = root / "out"
dst_dir = out / "series"
dst_dir.mkdir(parents=True, exist_ok=True)


def safe(name):
    return re.sub(r"[\\/:*?\"<>|]", "_", name).strip()


groups = {}
for item in series:
    groups.setdefault(item["platform"], []).append(item["name"])

# cvi 是【纯固件 JSAPI】平台, 不对应任何具体系列(它是没有自带原生库的机型的兜底)。
# 它仍然会被构建, 但不进对外发布的系列资产 —— 避免同一个包既叫系列名又叫平台名。
FIRMWARE_ONLY = "cvi"

missing = []
made = []
for platform, names in groups.items():
    if platform in FIRMWARE_ONLY:
        continue
    if platform not in cfg:
        missing.append(platform + ": cfg.json 中没有该平台")
        continue
    src = out / (appid + "." + vn + "-" + cfg[platform]["artifact"] + ".amr")
    if not src.exists():
        missing.append(platform + ": 缺少 " + src.name)
        continue
    # 资产名必须是 ASCII：GitHub 上传会把非 ASCII 文件名截断成 "."，
    # 因此显式使用 cfg.json 里每个平台的 asset 字段。
    label = cfg[platform]["asset"]
    dst = dst_dir / (safe(label) + ".amr")
    dst.write_bytes(src.read_bytes())
    made.append({
        "asset": dst.name,
        "series": names,
        "platform": platform,
        "tier": cfg[platform].get("tier", ""),
        "devices": cfg[platform].get("devices", ""),
    })

if missing:
    print("系列包生成失败:")
    for m in missing:
        print("  " + m)
    sys.exit(1)

print("按平台合并后 " + str(len(made)) + " 个包:")
for item in made:
    print("  " + item["asset"] + "  <- " + item["platform"] +
          " [" + item.get("tier", "") + "] (" + ", ".join(item["series"]) + ")")

report = out / "series-index.json"
report.write_text(json.dumps(made, ensure_ascii=False, indent=2))
