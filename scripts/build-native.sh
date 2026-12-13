#!/usr/bin/env bash
# 交叉编译 libjsapi_penctl.so（aarch64 Buildroot 工具链由 CI 下载，不进仓库）。
#
#   CXX=/path/to/aarch64-...-g++ ./scripts/build-native.sh ui/libs/libjsapi_penctl.so
#
# 与 wifi-login 的 build-panet-universal.sh 同源：同样校验架构、导出符号与 GLIBC/GLIBCXX 上限。
set -euo pipefail

ROOT_DIR="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

OUTPUT="${1:-ui/libs/libjsapi_penctl.so}"
[[ "$OUTPUT" != /* ]] && OUTPUT="$ROOT_DIR/$OUTPUT"

CXX="${CXX:-aarch64-linux-gnu-g++}"
CXX_BASE="$(basename -- "$CXX")"
TOOL_PREFIX="${TOOL_PREFIX:-${CXX_BASE%g++*}}"
CXX_DIR="$(cd -- "$(dirname -- "$CXX")" 2>/dev/null && pwd || true)"
READELF="${READELF:-${TOOL_PREFIX}readelf}"
NM="${NM:-${TOOL_PREFIX}nm}"

for tool_var in READELF NM; do
  tool_path="${!tool_var}"
  if ! command -v "$tool_path" >/dev/null 2>&1 && [[ -n "$CXX_DIR" && -x "$CXX_DIR/$tool_path" ]]; then
    printf -v "$tool_var" '%s' "$CXX_DIR/$tool_path"
  fi
done

for tool in "$CXX" "$READELF" "$NM"; do
  command -v "$tool" >/dev/null 2>&1 || { echo "error: 缺少构建工具 $tool" >&2; exit 1; }
done

TRIPLET="$("$CXX" -dumpmachine)"
case "$TRIPLET" in
  aarch64-*linux*) EXPECT_ARCH="AArch64"; EXPECT_CLASS="ELF64" ;;
  arm*-*linux*)    EXPECT_ARCH="ARM";     EXPECT_CLASS="ELF32" ;;
  *) echo "error: $CXX 目标为 $TRIPLET，期望 aarch64/arm linux" >&2; exit 1 ;;
esac
echo "==> 工具链: $CXX ($TRIPLET)"

[[ -f native/penctl/penctl.cpp ]] || { echo "error: 缺少 native/penctl/penctl.cpp" >&2; exit 1; }
SDK_SOURCES=(native/sdk/src/jqutil_v2/*.cpp)
[[ -f "${SDK_SOURCES[0]}" ]] || { echo "error: 缺少 native/sdk/src/jqutil_v2" >&2; exit 1; }

mkdir -p "$(dirname -- "$OUTPUT")"
TMP_OUTPUT="$(mktemp "${OUTPUT}.tmp.XXXXXX")"
trap 'rm -f -- "$TMP_OUTPUT"' EXIT

echo "==> 编译 libjsapi_penctl.so"
"$CXX" -static-libgcc -static-libstdc++ -std=c++17 -fPIC -shared -Os -pthread \
  -I native/sdk/include \
  native/penctl/penctl.cpp "${SDK_SOURCES[@]}" \
  -o "$TMP_OUTPUT" -ldl

echo "==> 校验架构与导出符号"
"$READELF" -h "$TMP_OUTPUT" | grep -Eq "Class:[[:space:]]+$EXPECT_CLASS"
"$READELF" -h "$TMP_OUTPUT" | grep -Eq "Machine:.*$EXPECT_ARCH"
"$NM" -D --defined-only "$TMP_OUTPUT" | grep -Eq '[[:space:]]custom_init_jsapis$'

VERSION_REFS="$("$READELF" --wide --version-info "$TMP_OUTPUT" |
  grep -oE 'GLIBC(XX)?_[0-9]+(\.[0-9]+)+' | sort -Vu || true)"

check_ceiling() {
  local ns="$1" allowed="$2" refs max highest
  refs="$(printf '%s\n' "$VERSION_REFS" | grep "^${ns}_" || true)"
  if [[ -z "$refs" ]]; then
    # 该命名空间没有动态依赖：例如 -static-libstdc++ 之后不再引用 GLIBCXX_*，这是更安全的结果
    echo "    ${ns}: 无动态依赖（已静态链接）"
    return 0
  fi
  max="$(printf '%s\n' "$refs" | sed "s/^${ns}_//" | sort -V | tail -n 1)"
  highest="$(printf '%s\n' "$allowed" "$max" | sort -V | tail -n 1)"
  [[ "$highest" == "$allowed" ]] || { echo "error: ${ns}_${max} 超过上限 ${ns}_${allowed}" >&2; exit 1; }
  echo "    ${ns} 最高: ${max} (允许 <= ${allowed})"
}

[[ "${ABI_GLIBC:-2.29}" == "none" ]] || check_ceiling GLIBC "${ABI_GLIBC:-2.29}"
check_ceiling GLIBCXX "${ABI_GLIBCXX:-3.4.25}"

echo "==> NEEDED:"
"$READELF" -d "$TMP_OUTPUT" | grep '(NEEDED)' || true
chmod 0755 "$TMP_OUTPUT"
mv -f -- "$TMP_OUTPUT" "$OUTPUT"
trap - EXIT
echo "==> 产出 $OUTPUT"
sha256sum "$OUTPUT"
