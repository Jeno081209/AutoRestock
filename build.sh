#!/usr/bin/env bash
# 构建 自动补货/自动图腾 AutoRestock（preloader 原生模组，arm64-v8a / MC Bedrock 1.26.62 / 1.26.66 / 1.26.70）
#
# 一条命令完成：编译 → 链接 → strip → 三条出厂自检 → 落到 dist/
# 依赖：source <WS>/.tools/env.sh 提供 CC/CXX/STRIP/NDK_SYSROOT
#
# 用法：bash build.sh                          # 只构建（无图腾分支）
#       bash build.sh --package                # 构建 + 打包 .levipack
#       bash build.sh --variant unrestricted --package   # 无限制分支
# 分支（见 src/Variant.hpp）：nototem（默认）= 完全不提供图腾/副手补货；unrestricted = 不设任何限制。
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
WS="$(cd "$ROOT/../.." && pwd)"
OUT="$ROOT/build"
DIST="$ROOT/dist"
SO_NAME="libautorestock.so"

# shellcheck disable=SC1091
source "$WS/.tools/env.sh" >/dev/null

VARIANT="nototem"
for arg in "$@"; do
    case "$arg" in
        --variant=*) VARIANT="${arg#--variant=}" ;;
        unrestricted|nototem) VARIANT="$arg" ;;
    esac
done
case "$VARIANT" in
    nototem|unrestricted) ;;
    *) echo "error: 未知分支 $VARIANT（只支持 nototem / unrestricted）" >&2; exit 1 ;;
esac

API="${ANDROID_API:-26}"
SYSROOT_INC="$NDK_SYSROOT/usr/include"
SYSROOT_LIB="$NDK_SYSROOT/usr/lib/aarch64-linux-android/$API"
SYSROOT_LIB_TOP="$NDK_SYSROOT/usr/lib/aarch64-linux-android"
LIBCXX_INC="$SYSROOT_INC/c++/v1"
ARCH_INC="$SYSROOT_INC/aarch64-linux-android"
RT_LIB="$NDK_SYSROOT/libclang_rt.builtins-aarch64-android.a"
UNWIND_LIB="$NDK_SYSROOT/libunwind.a"
PRELOADER_STUB="$WS/.tools/preloader/lib/libpreloader-1.5.16.so"
TARGET="aarch64-linux-android${API}"

[[ -x "$CXX" ]] || { echo "error: CXX=$CXX 不存在（先 source .tools/env.sh）" >&2; exit 1; }
[[ -f "$PRELOADER_STUB" ]] || { echo "error: 缺 preloader 桩 $PRELOADER_STUB" >&2; exit 1; }

CXXFLAGS=(
    --target="$TARGET"
    --sysroot="$NDK_SYSROOT"
    -I"$WS/.tools/inc"
    -std=c++20
    -fPIC
    -Os
    -fvisibility=hidden
    -fvisibility-inlines-hidden
    -fno-rtti
    -fno-unwind-tables
    -fno-asynchronous-unwind-tables
    -fno-stack-protector
    -fno-exceptions
    -fmerge-all-constants
    -ffunction-sections
    -fdata-sections
    -Wall -Wextra -Wno-unused-parameter
    -isystem"$LIBCXX_INC"
    -isystem"$ARCH_INC"
    -isystem"$SYSROOT_INC"
    -I"$WS/.tools/preloader/include"
    -I"$WS/.tools/preloader/third_party/fmt"
    -I"$WS/.tools/preloader/third_party"
    -DFMT_HEADER_ONLY
    -I"$ROOT/src"
    -DAR_VARIANT_$(echo "$VARIANT" | tr '[:lower:]' '[:upper:]')
)

LDFLAGS=(
    --target="$TARGET"
    -shared
    -nostdlib
    -Wl,-z,max-page-size=16384
    -Wl,--hash-style=gnu
    -Wl,--gc-sections
    -Wl,--icf=all
    -Wl,--exclude-libs,ALL
    -L"$SYSROOT_LIB"
    -L"$SYSROOT_LIB_TOP"
    -Wl,--no-as-needed "$PRELOADER_STUB" -Wl,--as-needed
    "$UNWIND_LIB"
)

mkdir -p "$OUT" "$DIST"
rm -f "$OUT"/*.o

echo "==> 校验签名（禁止手抄字节：每条必须唯一命中目标库）"
for v in 26.66 26.62 26.70; do
    [[ -f "$WS/lib/$v/libminecraftpe.so" ]] || continue
    ( cd "$ROOT" && python3 "$ROOT/tools/verify_sigs.py" "$WS/lib/$v/libminecraftpe.so" )
done

echo "==> 编译"
for src in "$ROOT"/src/*.cpp; do
    obj="$OUT/$(basename "${src%.cpp}").o"
    echo "    $src"
    "$CXX" "${CXXFLAGS[@]}" -c "$src" -o "$obj"
done

echo "==> 链接"
"$CXX" "${LDFLAGS[@]}" \
    "$SYSROOT_LIB/crtbegin_so.o" \
    "$OUT"/*.o \
    -lc++_static -lc++abi -ldl -llog -lm -lc \
    "${RT_LIB}" \
    "$SYSROOT_LIB/crtend_so.o" \
    -o "$OUT/$SO_NAME"

if command -v "$STRIP" >/dev/null 2>&1; then
    cp "$OUT/$SO_NAME" "$OUT/$SO_NAME.unstripped"
    "$STRIP" --strip-all "$OUT/$SO_NAME"
fi

echo "==> 出厂自检"
EXPORTED="$(readelf --dyn-syms -W "$OUT/$SO_NAME" | awk 'NR>3 && $7 != "UND" {print $8}' | sort -u | tr '\n' ' ')"
if [ "$EXPORTED" != "PLGetModRegistration " ]; then
    echo "error: 导出面不是只有 PLGetModRegistration: [$EXPORTED]" >&2
    exit 1
fi
readelf -dW "$OUT/$SO_NAME" | grep -q 'Shared library: \[libpreloader.so\]' \
    || { echo "error: NEEDED 缺 libpreloader.so" >&2; exit 1; }
UNDEF_OWN="$(readelf --dyn-syms -W "$OUT/$SO_NAME" | awk '$7 == "UND" {print $8}' | grep -c '^_ZN2lm' || true)"
[ "${UNDEF_OWN:-0}" = "0" ] || { echo "error: $UNDEF_OWN 个未解析的自有符号（_ZN2lm…）" >&2; exit 1; }

cp "$OUT/$SO_NAME" "$DIST/$SO_NAME"
cp -f "$ROOT/icon.png" "$DIST/icon.png"   # 打包器只收 dist/ 里的图标
python3 "$ROOT/tools/make_manifest.py" "$VARIANT"
SIZE="$(stat -c%s "$DIST/$SO_NAME")"
SHA="$(sha256sum "$DIST/$SO_NAME" | cut -d' ' -f1)"
echo "    exports: PLGetModRegistration | NEEDED: ok | own symbols: resolved"
echo "==> 产物 [$VARIANT] $DIST/$SO_NAME  ${SIZE} B  sha256 ${SHA}"
printf '%s  %s\n' "$SHA" "$SO_NAME" > "$DIST/$SO_NAME.sha256"

# 需要发布包时：bash build.sh --package
for arg in "$@"; do
    if [ "$arg" = "--package" ]; then
        python3 "$ROOT/tools/make_levipack.py"
        break
    fi
done
