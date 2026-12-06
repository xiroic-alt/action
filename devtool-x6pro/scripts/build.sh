#!/usr/bin/env bash
# build.sh —— 一键构建「开发者工具」miniapp
#
#   1) zig 交叉编译原生插件 libjsapi_sshctl.so（aarch64）
#   2) 把 jsfmc 推上笔，用**笔自己的 QuickJS** 编译页面 JS → .js.bin
#   3) pack_amr.py 打成 .amr
#   4) 可选 --install：uninstall → install → start，并做真机自检
#
# 用法：
#   ./scripts/build.sh                      # 只构建
#   ./scripts/build.sh --version 2.2.6
#   ./scripts/build.sh --install            # 构建 + 装到笔上
#
# 环境变量：
#   PEN_SERIAL   笔的 ADB serial（默认 192.168.1.168:5555）
#   ZIG          zig 可执行文件路径（默认 /opt/tools/zig/zig）
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SERIAL="${PEN_SERIAL:-192.168.1.168:5555}"
ZIG="${ZIG:-/opt/tools/zig/zig}"
VERSION="${VERSION:-2.2.5}"
APPID="8001999000000042"
BUILD="$ROOT/build"
DIST="$ROOT/dist"

# 笔上 jsfmc 需要 LD_LIBRARY_PATH 带上厂商的 yddal 库
PEN_LIB="/oem/YoudaoDictPen/output/libs:/usr/lib:/lib"
JSFMC_REMOTE="/userdisk/skip_re/tools/jsfmc"

while [ $# -gt 0 ]; do
  case "$1" in
    --version) VERSION="$2"; shift 2 ;;
    --install) INSTALL=1; shift ;;
    --serial)  SERIAL="$2"; shift 2 ;;
    *) echo "未知参数: $1" >&2; exit 1 ;;
  esac
done

adb_() { adb -s "$SERIAL" "$@"; }
sh_()   { adb -s "$SERIAL" shell "$@"; }

# ---------------------------------------------------------------- 0. 前置检查
echo "[0/4] 检查工具链"
command -v adb >/dev/null || { echo "  缺少 adb"; exit 1; }
[ -x "$ZIG" ] || { echo "  缺少 zig：$ZIG（可用 ZIG=/path/to/zig 指定）"; exit 1; }
adb connect "$SERIAL" >/dev/null 2>&1 || true
adb_ shell id | grep -q 'uid=0' || { echo "  ADB 未认证（需要 root）"; exit 1; }

# ---------------------------------------------------------------- 1. 编译插件
echo "[1/4] 交叉编译原生插件 libjsapi_sshctl.so"
mkdir -p "$BUILD" "$DIST" "$ROOT/.cache"
# libquickjs.so 放在 .cache/ 而不是 build/：pack_amr.py 会把 src 目录下所有文件
# 都打进包里，而这个库是宿主自带的，打进去只会白占 600KB。
QJS_LIB="$ROOT/.cache/libquickjs.so"
if [ ! -f "$QJS_LIB" ]; then
  echo "      从笔上拉取 libquickjs.so（版本必须与宿主一致）"
  adb_ pull /usr/lib/libquickjs.so "$QJS_LIB" >/dev/null
fi
export ZIG_GLOBAL_CACHE_DIR="${TMPDIR:-/tmp}/zig-cache-global"
export ZIG_LOCAL_CACHE_DIR="${TMPDIR:-/tmp}/zig-cache-local"
"$ZIG" cc -target aarch64-linux-gnu.2.29 -shared -fPIC -O2 -fvisibility=hidden \
  -I "$ROOT/native/quickjs" "$ROOT/native/sshctl.c" "$QJS_LIB" \
  -o "$BUILD/libjsapi_sshctl.so" -lpthread
echo "      ✓ $(du -h "$BUILD/libjsapi_sshctl.so" | cut -f1)"

# ---------------------------------------------------------------- 2. 编译页面
echo "[2/4] 在笔上编译页面 JS → .js.bin"
sh_ "mkdir -p $(dirname "$JSFMC_REMOTE")" >/dev/null
adb_ push "$ROOT/tools/jsfmc" "$JSFMC_REMOTE" >/dev/null
sh_ "chmod +x $JSFMC_REMOTE" >/dev/null

# 模块名 → 输出文件名（框架按 <模块名>.js.bin 找页面）
compile_page() {   # $1=源文件 $2=模块名
  local src="$1" mod="$2"
  adb_ push "$src" "/tmp/build_${mod}.js" >/dev/null
  sh_ "export LD_LIBRARY_PATH=$PEN_LIB; $JSFMC_REMOTE -o /tmp/${mod}.bin -n ${mod}.js /tmp/build_${mod}.js" \
    | grep -q '源码)' || { echo "      ✗ 编译 $mod 失败"; exit 1; }
  adb_ pull "/tmp/${mod}.bin" "$BUILD/${mod}.js.bin" >/dev/null
  echo "      ✓ ${mod}.js.bin"
}
for m in Component BasePage index app selftest SelfTest; do
  compile_page "$ROOT/src/$m.js" "$m"
done
mkdir -p "$BUILD/pages/index"
cp "$BUILD/index.js.bin"    "$BUILD/pages/index/index.js.bin"
cp "$BUILD/selftest.js.bin" "$BUILD/pages/index/selftest.js.bin"
# app_icon.png 放到构建目录（pack_amr 需要）
cp "$ROOT/dist/app_icon.png" "$BUILD/app_icon.png"

# ---------------------------------------------------------------- 3. 打包
echo "[3/4] 打包 .amr"
AMR="$DIST/devtool-$VERSION.amr"
python3 "$ROOT/scripts/pack_amr.py" \
  --src "$BUILD" --out "$AMR" \
  --appid "$APPID" --name "开发者工具" --version "$VERSION" \
  --lib "arm64=$BUILD/libjsapi_sshctl.so" \
  --lib "arm64-orange=$BUILD/libjsapi_sshctl.so" | grep '^\[+' | head -1

# ---------------------------------------------------------------- 4. 安装
if [ "${INSTALL:-0}" = "1" ]; then
  echo "[4/4] 安装到笔"
  adb_ push "$AMR" /tmp/devtool.amr >/dev/null
  # 覆盖安装**不会**重新提取 libs/*.so，原生插件要生效必须先卸载
  sh_ "miniapp_cli uninstall $APPID" >/dev/null 2>&1 || true
  sleep 2
  sh_ "miniapp_cli install /tmp/devtool.amr"
  sleep 2
  sh_ "miniapp_cli start $APPID --index"
  sleep 5
  echo "      ✓ 已安装并启动"
else
  echo "[4/4] 跳过安装（加 --install 可自动装到笔上）"
fi

echo
echo "完成：$AMR"
